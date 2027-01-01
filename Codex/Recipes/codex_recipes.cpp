#include "codex_recipes.h"
#include "Icons/codex_icons.h"
#include "Plugin Core/Helpers/plugin_helpers.h"
#include "Plugin Core/codex_fields.h"

#include "Chimera_classes.hpp"
#include "Chimera_structs.hpp"
#include "AuCrafting_classes.hpp"
#include "AuCrafting_structs.hpp"
#include "AuItems_classes.hpp"
#include "AuItems_structs.hpp"
#include "AuActorPlacement_classes.hpp"
#include "MassSpawner_classes.hpp"
#include "AssetRegistry_classes.hpp"
#include "AssetRegistry_parameters.hpp"

#include <algorithm>
#include <cctype>
#include <map>
#include <regex>
#include <unordered_map>
#include <unordered_set>

// Builds the recipe list from the crafting buildings themselves rather than
// an asset-registry scan of every UCrItemRecipeData:
//
//  1. Buildings come from the live ACrCraftingRecipeOwner's
//     CrafterToRecipeMap (building -> base recipe collection), topped up
//     by an asset-registry scan of every UCrBuildingData. The game only
//     builds CrafterToRecipeMap from the technology keeper's current
//     building list, which leaves out upgrade-only buildings (Fabricator
//     Tier 2 etc.), so the registry scan resolves their collections itself
//     from the building's Mass entity config.
//
//  2. Each building's recipes are its base collection's Recipes PLUS every
//     collection a GameFeature has linked onto that base collection via
//     UGameFeatureAction_AddItemRecipeCollection
//     (UCrItemRecipeCollectionSubsystem::LinkedCollections). This mirrors
//     UCrItemRecipeCollectionSubsystem::GatherRecipes, minus its
//     "unlocked by the technology keeper" filter - the Codex lists
//     everything, locked or not. Reading only the base Recipes array is what
//     previously hid every GameFeature-added recipe (Arc Reactor, Neutrino
//     Missile, ...).
//
//  3. Buildings are grouped into tiers by asset name (BD_Crafter,
//     BD_CrafterTier2, BD_Crafter_Variant -> one "Fabricator" group with
//     Tier 1 and Tier 2) for the building browser.
//
// Runs on the game thread, posted from OnSessionLoaded (gated to
// ChimeraMain by the caller in plugin.cpp).
namespace CodexRecipes
{
	namespace
	{
		CatalogueSlot g_catalogue;

		using CollectionList = std::vector<SDK::UCrItemRecipeCollection*>;
		using LinkedCollectionMap = std::unordered_map<SDK::UCrItemRecipeCollection*, CollectionList>;

		struct CraftingBuilding
		{
			SDK::UCrBuildingData*         building   = nullptr;
			SDK::UCrItemRecipeCollection* collection = nullptr;
		};

		std::string ToLower(std::string s)
		{
			std::transform(s.begin(), s.end(), s.begin(),
				[](unsigned char c) { return static_cast<char>(std::tolower(c)); });
			return s;
		}

		bool LooksBroken(const std::string& text)
		{
			return text.find("MISSING STRING TABLE ENTRY") != std::string::npos;
		}

		// Blueprint/schematic "items" (unlock tokens, not real resources) show
		// up as recipe outputs but aren't things a player actually crafts -
		// filter them out of the Codex.
		bool IsBlueprintItem(SDK::UAuItemDataBase* item)
		{
			const SDK::EUIItemType* type = CodexFields::UIItemType.In(item);
			return type && *type == SDK::EUIItemType::BlueprintItem;
		}

		// Set when a game struct or function does not have the layout this code
		// reads: a call whose parameter block is not the one expected, or a map
		// the walk rejects. The refresh then stops and leaves the codex off,
		// the same as the feature being off, instead of guessing. Game thread only; cleared at the start of each refresh.
		bool g_layoutRejected = false;
		bool g_layoutLogged   = false;

		void RejectLayout(const char* what, const char* why)
		{
			g_layoutRejected = true;
			if (g_layoutLogged)
				return;
			g_layoutLogged = true;
			LOG_WARN("CodexRecipes: %s does not match the running game (%s); the recipe codex is off.", what, why);
		}

		// GetOutputItem and GetNeededResources hand back an FAuSimpleItem (or an
		// array of them) by value through ProcessEvent. The SDK's wrappers hold
		// the result in a compiled struct; this calls the function with a
		// parameter block of the size the running game gives it, and reads the
		// return value in place at the offset the game gives it
		// (PluginMap::ParamsBlockOf), so a build that resizes FAuSimpleItem or
		// adds a parameter does not turn the codex off or misplace the result.
		// `returnSize` is the size of the return value the codex reads it as.
		// The block is empty when the function is not as expected or the call did
		// not happen.
		PluginMap::ParamsBlock CallRecipeFunction(SDK::UCrItemRecipeData* recipe, const char* name,
			const PluginFieldSpec& paramsSize, const PluginFieldSpec& returnValue, uint32_t returnSize)
		{
			SDK::UFunction* function = recipe->Class ? recipe->Class->GetFunction("AuItemRecipeData", name) : nullptr;
			PluginMap::ParamsBlock call = PluginMap::ParamsBlockOf(paramsSize, { &returnValue });
			if (!function || !call || returnValue.resolvedSize != returnSize)
			{
				RejectLayout(name, "its return value is not the size the codex reads");
				return PluginMap::ParamsBlock(0, {});
			}

			// Marked native for the call and handed back as it was, the way the
			// SDK's own wrappers call it.
			const auto flags = function->FunctionFlags;
			function->FunctionFlags |= 0x400;
			bool called = false;
			try { called = PluginMap::Call(recipe, function, call); }
			catch (...) {}
			function->FunctionFlags = flags;
			return called ? std::move(call) : PluginMap::ParamsBlock(0, {});
		}

		// `simpleItem` is the game's FAuSimpleItem, read in place.
		RecipeItemRef MakeItemRef(const void* simpleItem)
		{
			RecipeItemRef ref;
			ref.count = CodexFields::CountOf(simpleItem);

			if (SDK::UAuItemDataBase* itemData = CodexFields::ItemOf(simpleItem))
			{
				ref.uniqueItemName = CodexFields::ItemKeyOf(itemData);
				ref.displayName    = CodexFields::DisplayNameOf(itemData);
				if (ref.displayName.empty())
					ref.displayName = ref.uniqueItemName;
				ref.itemImage = CodexIcons::ItemImage(ref.uniqueItemName);
			}

			// No item object: nothing to name, draw or look up.
			if (ref.displayName.empty())
				ref.displayName = "Unknown";

			return ref;
		}

		template <typename T>
		T* FindFirstInstance(const char* className)
		{
			IPluginHooks* hooks = GetHooks();
			IPluginObjectWalker* walker = hooks ? hooks->ObjectWalker : nullptr;
			if (!walker || !walker->IsReady())
				return nullptr;

			PluginObjectInfo info{};
			int total = walker->FindObjectsByClassNameInto(className, PluginObjectLookup_InstanceOnly, &info, 1);
			return total > 0 ? reinterpret_cast<T*>(info.object) : nullptr;
		}

		// Snapshot of UCrItemRecipeCollectionSubsystem::LinkedCollections
		// (base collection -> collections GameFeatures added to it). There's
		// one subsystem per world, and stale worlds can linger until GC, so
		// merge every instance rather than trusting the first.
		//
		// The map's values are FNestedItemRecipeCollectionArray at the size the
		// running game reflects, so it is walked at that stride
		// (PluginMap::ScriptMapView) and not through the compiled SDK::TMap. A
		// map the walk rejects sets g_layoutRejected and gives nothing.
		LinkedCollectionMap CollectLinkedCollections()
		{
			LinkedCollectionMap result;

			IPluginHooks* hooks = GetHooks();
			IPluginObjectWalker* walker = hooks ? hooks->ObjectWalker : nullptr;
			if (!walker || !walker->IsReady())
				return result;

			constexpr int kMaxSubsystems = 8;
			PluginObjectInfo infos[kMaxSubsystems]{};
			int total = walker->FindObjectsByClassNameInto("CrItemRecipeCollectionSubsystem", PluginObjectLookup_InstanceOnly, infos, kMaxSubsystems);
			total = (std::min)(total, kMaxSubsystems);

			for (int i = 0; i < total; ++i)
			{
				auto* subsystem = reinterpret_cast<SDK::UCrItemRecipeCollectionSubsystem*>(infos[i].object);
				if (!subsystem)
					continue;

				try
				{
					auto* linkedMap = CodexFields::LinkedCollections.In(subsystem);
					if (!linkedMap)
						continue;
					// Pointer and TArray size and alignment are compiled in; that is safe
					// because ScriptMapView::Validate rejects a wrong stride.
					// The key is a pointer. The value is a struct of one TArray, so it
					// aligns as a TArray does; a build that gave it a wider member
					// fails the walk's checks instead of being read at a guessed stride.
					const PluginMap::ScriptMapView map(linkedMap, PluginMap::MapLayout(
						sizeof(void*), alignof(void*),
						CodexFields::NestedCollectionsSize.resolvedSize, alignof(SDK::TArray<uint8_t>)));
					if (!map)
					{
						RejectLayout("LinkedCollections", map.ReasonText());
						return LinkedCollectionMap();
					}
					map.ForEach([&](uint8_t* key, uint8_t* value)
					{
						SDK::UCrItemRecipeCollection* base = *reinterpret_cast<SDK::UCrItemRecipeCollection**>(key);
						if (!base)
							return;

						CollectionList& linked = result[base];
						const auto* extras = CodexFields::LinkedList.In(value);
						if (!extras)
							return;
						for (SDK::UCrItemRecipeCollection* extra : *extras)
						{
							if (extra && std::find(linked.begin(), linked.end(), extra) == linked.end())
							{
								linked.push_back(extra);
								LOG_TRACE("CodexRecipes: [linked] %s += %s (subsystem %d)",
									base->GetName().c_str(), extra->GetName().c_str(), i);
							}
						}
					});
				}
				catch (...)
				{
					LOG_DEBUG("CodexRecipes: exception while walking LinkedCollections.");
				}
			}

			return result;
		}

		// Object/package lookup trampolines, resolved via the AOB-scanned
		// addresses the modloader exposes. Used to load building data / entity
		// config packages nothing has loaded yet.
		using StaticFindObjectByNameFn = SDK::UObject*  (__fastcall*)(SDK::UClass*, SDK::UObject*, const wchar_t*, bool);
		using FindPackageFn            = SDK::UPackage* (__fastcall*)(SDK::UObject*, const wchar_t*);
		using PackageFullyLoadFn       = void           (__fastcall*)(SDK::UPackage*);
		using LoadPackageFn            = SDK::UPackage* (__fastcall*)(SDK::UPackage*, const wchar_t*, uint32_t, void*, const void*);

		StaticFindObjectByNameFn g_staticFindObjectByName = nullptr;
		FindPackageFn            g_findPackage             = nullptr;
		PackageFullyLoadFn       g_packageFullyLoad        = nullptr;
		LoadPackageFn            g_loadPackage             = nullptr;
		bool                     g_engineFnsResolveTried   = false;

		bool ResolveEngineLookupFunctions()
		{
			if (g_engineFnsResolveTried)
				return g_staticFindObjectByName && g_findPackage && g_packageFullyLoad && g_loadPackage;

			g_engineFnsResolveTried = true;

			IPluginHooks* hooks = GetHooks();
			IPluginEngineEvents* engine = hooks ? hooks->Engine : nullptr;
			if (!engine)
				return false;

			if (uintptr_t address = engine->GetStaticFindObjectByNameAddress())
				g_staticFindObjectByName = reinterpret_cast<StaticFindObjectByNameFn>(address);
			if (uintptr_t address = engine->GetFindPackageAddress())
				g_findPackage = reinterpret_cast<FindPackageFn>(address);
			if (uintptr_t address = engine->GetPackageFullyLoadAddress())
				g_packageFullyLoad = reinterpret_cast<PackageFullyLoadFn>(address);
			if (uintptr_t address = engine->GetLoadPackageAddress())
				g_loadPackage = reinterpret_cast<LoadPackageFn>(address);

			if (!g_staticFindObjectByName || !g_findPackage || !g_packageFullyLoad || !g_loadPackage)
			{
				LOG_WARN("CodexRecipes: failed to resolve object/package lookup functions - tiered buildings may be missing.");
				return false;
			}
			return true;
		}

		// Finds (loading the package if needed) the asset packageName.assetName.
		SDK::UObject* LoadAsset(const std::string& packageName, const std::string& assetName, SDK::UClass* cls)
		{
			// A null FName stringifies as "None", and FindPackage raises a
			// Fatal log (crash) when asked for a package named "None".
			if (packageName.empty() || assetName.empty() || packageName == "None" || assetName == "None")
				return nullptr;
			if (!ResolveEngineLookupFunctions())
				return nullptr;

			const std::wstring packageNameW(packageName.begin(), packageName.end());
			const std::wstring assetNameW(assetName.begin(), assetName.end());

			SDK::UPackage* package = g_findPackage(nullptr, packageNameW.c_str());
			if (package)
				g_packageFullyLoad(package);
			else
				package = g_loadPackage(nullptr, packageNameW.c_str(), 0, nullptr, nullptr);
			if (!package)
				return nullptr;

			SDK::UObject* obj = g_staticFindObjectByName(cls, package, assetNameW.c_str(), false);
			return (obj && obj->IsA(cls)) ? obj : nullptr;
		}

		// False, and logged the first time, when the game's parameter block is not
		// the size of the struct compiled in here.
		bool SameParamsSize(const PluginFieldSpec& game, size_t ours, const char* function, bool& logged)
		{
			if (game.resolvedSize == ours)
				return true;
			if (!logged)
				LOG_WARN("CodexRecipes: %s takes %u bytes of parameters in this game, not %u; it is not called.",
					function, static_cast<unsigned>(game.resolvedSize), static_cast<unsigned>(ours));
			logged = true;
			return false;
		}

		SDK::UObject* CallGetAssetRegistry()
		{
			SDK::UAssetRegistryHelpers* cdo = SDK::UAssetRegistryHelpers::GetDefaultObj();
			if (!cdo)
				return nullptr;

			static SDK::UFunction* func = nullptr;
			if (!func)
				func = SDK::UAssetRegistryHelpers::StaticClass()->GetFunction("AssetRegistryHelpers", "GetAssetRegistry");
			if (!func)
				return nullptr;

			static bool logged = false;
			if (!SameParamsSize(CodexFields::GetRegistryParamsSize,
					SDK_PARMS_SIZE(SDK::Params::AssetRegistryHelpers_GetAssetRegistry, ReturnValue), "GetAssetRegistry", logged))
				return nullptr;

			SDK::Params::AssetRegistryHelpers_GetAssetRegistry parms{};
			const auto flags = func->FunctionFlags;
			func->FunctionFlags |= 0x400;
			cdo->ProcessEvent(func, &parms);
			func->FunctionFlags = flags;

			return parms.ReturnValue.GetObjectRef();
		}

		// Every UCrBuildingData asset in the game, loaded - including
		// upgrade-only tiers that nothing in the session has touched yet.
		std::vector<SDK::UCrBuildingData*> ScanAllBuildingData()
		{
			std::vector<SDK::UCrBuildingData*> result;
			if (!CodexFields::BuildingScan.On())
				return result;

			SDK::UObject* registryObject = CallGetAssetRegistry();
			if (!registryObject)
			{
				LOG_WARN("CodexRecipes: could not resolve the asset registry.");
				return result;
			}

			static SDK::UFunction* func = nullptr;
			if (!func)
				func = SDK::IAssetRegistry::StaticClass()->GetFunction("AssetRegistry", "GetAssetsByClass");
			if (!func)
			{
				LOG_WARN("CodexRecipes: could not resolve IAssetRegistry::GetAssetsByClass.");
				return result;
			}

			static bool logged = false;
			if (!SameParamsSize(CodexFields::AssetsByClassParamsSize,
					SDK_PARMS_SIZE(SDK::Params::AssetRegistry_GetAssetsByClass, ReturnValue), "GetAssetsByClass", logged))
				return result;

			SDK::Params::AssetRegistry_GetAssetsByClass parms{};
			parms.ClassPathName = SDK::UKismetSystemLibrary::MakeTopLevelAssetPath(
				SDK::FString(L"/Script/Chimera"), SDK::FString(L"CrBuildingData"));
			parms.bSearchSubClasses = true;

			const auto flags = func->FunctionFlags;
			func->FunctionFlags |= 0x400;
			registryObject->ProcessEvent(func, &parms);
			func->FunctionFlags = flags;

			SDK::UClass* buildingClass = SDK::UCrBuildingData::StaticClass();
			std::unordered_set<SDK::UCrBuildingData*> seen;
			for (const SDK::FAssetData& asset : parms.OutAssetData)
			{
				const std::string packageName = asset.PackageName.GetRawString();
				const std::string assetName   = asset.AssetName.ToString();
				SDK::UObject* obj = LoadAsset(packageName, assetName, buildingClass);
				auto* building = static_cast<SDK::UCrBuildingData*>(obj);
				if (!building)
				{
					LOG_TRACE("CodexRecipes: [building] %s.%s - FILTERED: asset failed to load.", packageName.c_str(), assetName.c_str());
					continue;
				}
				if (seen.insert(building).second)
					result.push_back(building);
			}

			LOG_INFO("CodexRecipes: asset registry lists %d building data asset(s), %d loaded.",
				parms.OutAssetData.Num(), static_cast<int>(result.size()));
			return result;
		}

		// Resolves a building's recipe collection the same way
		// ACrCraftingRecipeOwner::CreateCrafterRecipeMap does: find the
		// UCrBuildingCraftingTrait on its Mass entity config (walking parent
		// configs too) and read CraftingParameters.RecipeCollection. Loads
		// the entity config's package if it isn't in memory yet.
		enum class CollectionLookup { Found, NoConfig, NoCraftingTrait, NoCollection };

		CollectionLookup FindBuildingCollection(SDK::UCrBuildingData* building, SDK::UCrItemRecipeCollection*& outCollection)
		{
			outCollection = nullptr;

			const auto* entityType = CodexFields::EntityType.In(building);
			if (!entityType)
				return CollectionLookup::NoConfig;

			SDK::UMassEntityConfigAsset* config = CodexFields::ValueOr<SDK::UMassEntityConfigAsset*>(CodexFields::EntityConfigPtr, entityType);
			const auto* configRef = CodexFields::EntityConfigRef.In(entityType);
			if (!config && configRef)
				config = configRef->Get();
			if (!config && configRef)
			{
				const auto& path = configRef->ObjectID.AssetPath;
				config = static_cast<SDK::UMassEntityConfigAsset*>(LoadAsset(
					path.PackageName.GetRawString(), path.AssetName.ToString(), SDK::UMassEntityConfigAsset::StaticClass()));
			}
			if (!config)
				return CollectionLookup::NoConfig;

			SDK::UClass* traitClass = SDK::UCrBuildingCraftingTrait::StaticClass();
			for (int depth = 0; config && depth < 8; ++depth)
			{
				for (SDK::UMassEntityTraitBase* trait : config->Config.Traits)
				{
					if (trait && trait->IsA(traitClass))
					{
						const auto* parameters = CodexFields::CraftingParameters.In(static_cast<SDK::UCrBuildingCraftingTrait*>(trait));
						outCollection = CodexFields::ValueOr<SDK::UCrItemRecipeCollection*>(CodexFields::RecipeCollection, parameters);
						return outCollection ? CollectionLookup::Found : CollectionLookup::NoCollection;
					}
				}
				config = config->Config.Parent;
			}

			return CollectionLookup::NoCraftingTrait;
		}

		// Buildings that can't craft anything - skipped before touching their
		// entity config so the scan doesn't load hundreds of drone lanes,
		// walls and foundations for nothing.
		bool CanSkipBuildingType(SDK::UCrBuildingData* building)
		{
			switch (CodexFields::TypeOf(building))
			{
			case SDK::ECrBuildingType::Habitat:
			case SDK::ECrBuildingType::Power:
			case SDK::ECrBuildingType::Transport:
			case SDK::ECrBuildingType::Defensive:
			case SDK::ECrBuildingType::CustomBuilding:
			case SDK::ECrBuildingType::TemperatureManagement:
			case SDK::ECrBuildingType::Test:
				return true;
			default:
				return false;
			}
		}

		std::vector<CraftingBuilding> CollectCraftingBuildings()
		{
			std::vector<CraftingBuilding> result;
			std::unordered_set<SDK::UCrBuildingData*> seen;

			auto* owner = FindFirstInstance<SDK::ACrCraftingRecipeOwner>("CrCraftingRecipeOwner");
			if (auto* recipeMap = CodexFields::CrafterToRecipeMap.In(owner))
			{
				try
				{
					for (auto& pair : *recipeMap)
					{
						SDK::UCrBuildingData*         building   = pair.Key();
						SDK::UCrItemRecipeCollection* collection = pair.Value();
						if (!building || !collection)
						{
							LOG_TRACE("CodexRecipes: [building] %s (recipe owner) - FILTERED: null %s.",
								building ? building->GetName().c_str() : "<null>", building ? "collection" : "building");
							continue;
						}
						if (seen.insert(building).second)
						{
							result.push_back({ building, collection });
							LOG_TRACE("CodexRecipes: [building] %s (recipe owner) - KEPT -> %s",
								building->GetName().c_str(), collection->GetName().c_str());
						}
					}
				}
				catch (...)
				{
					LOG_DEBUG("CodexRecipes: exception while walking CrafterToRecipeMap.");
				}
			}
			else
			{
				LOG_DEBUG("CodexRecipes: no CrCraftingRecipeOwner instance found.");
			}

			const size_t fromOwner = result.size();

			int skippedType = 0, noConfig = 0, noTrait = 0, noCollection = 0;

			try
			{
				for (SDK::UCrBuildingData* building : ScanAllBuildingData())
				{
					if (seen.count(building))
						continue;
					if (CanSkipBuildingType(building))
					{
						++skippedType;
						LOG_TRACE("CodexRecipes: [building] %s (asset scan) - FILTERED: non-crafting building type %d.",
							building->GetName().c_str(), static_cast<int>(CodexFields::TypeOf(building)));
						continue;
					}

					SDK::UCrItemRecipeCollection* collection = nullptr;
					CollectionLookup lookup = CollectionLookup::NoConfig;
					bool lookupThrew = false;
					try { lookup = FindBuildingCollection(building, collection); }
					catch (...) { lookupThrew = true; }

					const char* skipReason = nullptr;
					switch (lookup)
					{
					case CollectionLookup::NoConfig:        ++noConfig;     skipReason = lookupThrew ? "exception resolving entity config" : "no entity config"; break;
					case CollectionLookup::NoCraftingTrait: ++noTrait;      skipReason = "no crafting trait on entity config"; break;
					case CollectionLookup::NoCollection:    ++noCollection; skipReason = "crafting trait has no recipe collection"; break;
					case CollectionLookup::Found:           break;
					}
					if (skipReason)
					{
						LOG_TRACE("CodexRecipes: [building] %s (asset scan, type %d) - FILTERED: %s.",
							building->GetName().c_str(), static_cast<int>(CodexFields::TypeOf(building)), skipReason);
						continue;
					}

					seen.insert(building);
					result.push_back({ building, collection });
					LOG_INFO("CodexRecipes: + %s (type %d) -> %s",
						building->GetName().c_str(), static_cast<int>(CodexFields::TypeOf(building)), collection->GetName().c_str());
				}
			}
			catch (...)
			{
				LOG_WARN("CodexRecipes: exception while scanning building data assets.");
			}

			LOG_INFO("CodexRecipes: found %d crafting building(s) (%d from the recipe owner, %d from the asset scan); "
				"skipped %d non-crafting type(s), %d without an entity config, %d without a crafting trait, %d without a collection.",
				static_cast<int>(result.size()), static_cast<int>(fromOwner), static_cast<int>(result.size() - fromOwner),
				skippedType, noConfig, noTrait, noCollection);

			return result;
		}

		// Mirrors UCrItemRecipeCollectionSubsystem::GatherRecipes: linked
		// (GameFeature-added) collections first, then the base collection.
		std::vector<SDK::UCrItemRecipeData*> GatherRecipes(SDK::UCrItemRecipeCollection* collection, const LinkedCollectionMap& linked,
			const std::string& buildingName)
		{
			std::vector<SDK::UCrItemRecipeData*> result;
			std::unordered_set<SDK::UCrItemRecipeData*> seen;

			auto append = [&](SDK::UCrItemRecipeCollection* source, const char* kind)
			{
				if (!source)
					return;
				const auto* sourceRecipes = CodexFields::Recipes.In(source);
				if (!sourceRecipes)
					return;
				const std::string sourceName = source->GetName();
				LOG_TRACE("CodexRecipes: [collection] %s <- %s collection %s (%d recipe slot(s))",
					buildingName.c_str(), kind, sourceName.c_str(), sourceRecipes->Num());
				for (SDK::UCrItemRecipeData* recipe : *sourceRecipes)
				{
					if (!recipe)
					{
						LOG_TRACE("CodexRecipes: [recipe] <null> in %s (%s) - FILTERED: null entry in collection.",
							sourceName.c_str(), buildingName.c_str());
						continue;
					}
					if (seen.insert(recipe).second)
						result.push_back(recipe);
				}
			};

			auto it = linked.find(collection);
			if (it != linked.end())
			{
				for (SDK::UCrItemRecipeCollection* extra : it->second)
					append(extra, "linked");
			}
			append(collection, "base");

			return result;
		}

		// Returns false for recipes that shouldn't appear in the Codex
		// (blueprint unlocks, placeholder/untranslated entries), with the
		// reason in outReason.
		bool BuildRecipeInfo(SDK::UCrItemRecipeData* recipe, RecipeInfo& info, std::string& outReason)
		{
			const std::string recipeName = recipe->GetName();

			// Buildings without real recipes yet (Chemical Processor, Player, ...)
			// ship a CR_PlaceholderCraftingRecipe - not something to list.
			if (ToLower(recipeName).find("placeholder") != std::string::npos)
			{
				outReason = "recipe asset name contains 'Placeholder'";
				return false;
			}

			info.nativeRecipe     = static_cast<void*>(recipe);
			info.key              = recipeName;
			info.buildTimeSeconds = CodexFields::ValueOr<float>(CodexFields::RecipeBuildTime, recipe);

			PluginMap::ParamsBlock output = CallRecipeFunction(recipe, "GetOutputItem",
				CodexFields::OutputItemParamsSize, CodexFields::OutputItemReturn, CodexFields::SimpleItemSize.resolvedSize);
			const uint8_t* outputItem = output.Param("ReturnValue");
			if (!outputItem)
			{
				outReason = "GetOutputItem() gave no item";
				return false;
			}

			SDK::UAuItemDataBase* outputData = CodexFields::ItemOf(outputItem);
			if (!outputData)
			{
				outReason = "output item is null";
				return false;
			}
			if (IsBlueprintItem(outputData))
			{
				outReason = "output item '" + CodexFields::UniqueNameOf(outputData) + "' is a BlueprintItem";
				return false;
			}

			info.output = MakeItemRef(outputItem);
			if (LooksBroken(info.output.displayName))
			{
				outReason = "output item '" + info.output.uniqueItemName + "' has a missing string table entry";
				return false;
			}

			// The returned array's elements are FAuSimpleItem at the live size, so
			// they are stepped by it (the array is typed as bytes) and read in place.
			PluginMap::ParamsBlock needed = CallRecipeFunction(recipe, "GetNeededResources",
				CodexFields::NeededResourcesParamsSize, CodexFields::NeededResourcesReturn, sizeof(SDK::TArray<uint8_t>)); // compiled-in TArray size; CallRecipeFunction rejects any other return size
			const auto* resources = reinterpret_cast<const SDK::TArray<uint8_t>*>(needed.Param("ReturnValue"));
			if (!resources)
			{
				outReason = "GetNeededResources() gave no list";
				return false;
			}

			try
			{
				for (int32_t n = 0; n < resources->Num(); ++n)
				{
					const uint8_t* resource = PluginMap::ElementAt(*resources, n, CodexFields::SimpleItemSize);
					if (!resource)
						break;
					if (IsBlueprintItem(CodexFields::ItemOf(resource)))
					{
						LOG_TRACE("CodexRecipes: [recipe] %s - dropped input '%s' (BlueprintItem).",
							recipeName.c_str(), CodexFields::UniqueNameOf(CodexFields::ItemOf(resource)).c_str());
						continue;
					}
					RecipeItemRef inputRef = MakeItemRef(resource);
					if (LooksBroken(inputRef.displayName))
					{
						LOG_TRACE("CodexRecipes: [recipe] %s - dropped input '%s' (missing string table entry).",
							recipeName.c_str(), inputRef.uniqueItemName.c_str());
						continue;
					}
					info.inputs.push_back(std::move(inputRef));
				}
			}
			catch (...)
			{
				LOG_TRACE("CodexRecipes: [recipe] %s - exception reading needed resources; inputs may be incomplete.", recipeName.c_str());
			}

			if (const SDK::FText* displayText = CodexFields::RecipeDisplayText.In(recipe))
				info.displayName = SDK::UKismetTextLibrary::Conv_TextToString(*displayText).ToString();
			if (info.displayName.empty() || LooksBroken(info.displayName))
				info.displayName = info.output.displayName;

			if (info.buildTimeSeconds > 0.0f)
				info.outputsPerMinute = (static_cast<float>(info.output.count) / info.buildTimeSeconds) * 60.0f;

			return true;
		}

		// Splits a building asset name into a tier-independent key and a tier:
		//   BD_Crafter          -> BD_Crafter, 1
		//   BD_CrafterTier2     -> BD_Crafter, 2
		//   BD_Crafter_Variant  -> BD_Crafter, 1
		//   BD_Something_T3     -> BD_Something, 3
		void ParseBuildingAssetName(const std::string& assetName, std::string& outKey, int& outTier)
		{
			static const std::regex kVariantSuffix(R"(_?variants?$)", std::regex::icase);
			// Case-sensitive: asset names are PascalCase, and this must not
			// match inside words like "Frontier".
			static const std::regex kTierWord(R"(_?Tier_?(\d*))");
			// For a name the game spells in another case this run; it needs an
			// underscore or a number, so a plain "Frontier" is not a tier.
			static const std::regex kTierAnyCase(R"((?:_Tier_?(\d*)|Tier_?(\d+))(?=_|$))", std::regex::icase);
			static const std::regex kTierShort(R"(_T(\d+)(?=_|$))", std::regex::icase);

			std::string key = std::regex_replace(assetName, kVariantSuffix, "");
			int tier = 1;

			std::smatch match;
			if (std::regex_search(key, match, kTierWord) || std::regex_search(key, match, kTierShort) ||
				std::regex_search(key, match, kTierAnyCase))
			{
				for (size_t group = 1; group < match.size(); ++group)
				{
					if (match[group].matched && match[group].length() > 0)
						tier = (std::max)(1, std::atoi(match[group].str().c_str()));
				}
				key = match.prefix().str() + match.suffix().str();
			}

			outKey  = ToLower(key);
			outTier = tier;
		}

		// "Fabricator T2" / "Fabricator Tier 2" / "Fabricator Mk.2" /
		// "Fabricator II" -> "Fabricator". Only used when a group has no tier-1
		// building to borrow the base name from.
		std::string StripTierFromDisplayName(const std::string& name)
		{
			static const std::regex kTierSuffix(
				R"((\s+|\s*[\(\[]\s*)(tier|t|mk\.?|mark)\s*\d+\s*[\)\]]?\s*$|\s+(ii|iii|iv)\s*$)",
				std::regex::icase);
			std::string stripped = std::regex_replace(name, kTierSuffix, "");
			return stripped.empty() ? name : stripped;
		}

		std::string GetBuildingDisplayName(SDK::UCrBuildingData* building)
		{
			std::string name;
			if (const SDK::FText* nameText = CodexFields::BuildingName.In(building))
				name = SDK::UKismetTextLibrary::Conv_TextToString(*nameText).ToString();
			if (name.empty() || LooksBroken(name))
				name = building->GetName();
			return name;
		}

		// Go to item's key for a building, or empty. Game thread.
		std::string BuildingGoToKey(SDK::UCrBuildingData* building)
		{
			IPluginHooks* hooks = GetHooks();
			const SDK::FName* name = hooks
				? CodexFields::BuildingUniqueName.In(hooks->ObjectProperties, building) : nullptr;
			return name && !name->IsNone() ? "building." + name->ToString() : std::string();
		}

		void RefreshRecipesOnGameThread(void* context)
		{
			// A newer scan was asked for, or the codex was shut down.
			const uintptr_t generation = reinterpret_cast<uintptr_t>(context);
			if (!g_catalogue.IsCurrent(generation) || !CodexFields::RecipeCodex.On())
				return;

			std::vector<RecipeInfo>    recipes;
			std::vector<BuildingGroup> groups;

			LOG_INFO("CodexRecipes: scanning crafting buildings for recipes...");

			g_layoutRejected = false;

			try
			{
				const LinkedCollectionMap linked = CollectLinkedCollections();
				// A layout the game no longer matches builds an empty database.
				const std::vector<CraftingBuilding> buildings = g_layoutRejected
					? std::vector<CraftingBuilding>() : CollectCraftingBuildings();

				int linkedCount = 0;
				for (const auto& entry : linked)
					linkedCount += static_cast<int>(entry.second.size());

				// Per building: tier key/tier/display name/recipes. Built first so
				// group names (which borrow the tier-1 display name) can be
				// resolved before any recipe learns which building it's made in.
				struct ParsedBuilding
				{
					std::string key;
					int         tier = 1;
					std::string displayName;
					std::string goToKey;
					std::vector<SDK::UCrItemRecipeData*> recipes;
				};
				std::vector<ParsedBuilding> parsed;
				parsed.reserve(buildings.size());

				for (const CraftingBuilding& entry : buildings)
				{
					ParsedBuilding pb;
					std::string assetName;
					try
					{
						assetName = entry.building->GetName();
						ParseBuildingAssetName(assetName, pb.key, pb.tier);
						pb.displayName = GetBuildingDisplayName(entry.building);
						pb.goToKey     = BuildingGoToKey(entry.building);
						pb.recipes     = GatherRecipes(entry.collection, linked, assetName);
					}
					catch (...)
					{
						LOG_TRACE("CodexRecipes: [building] %s - FILTERED: exception while parsing name / gathering recipes.",
							assetName.empty() ? "<unknown>" : assetName.c_str());
						continue;
					}
					if (pb.recipes.empty())
					{
						LOG_TRACE("CodexRecipes: [building] %s ('%s') - FILTERED: collection %s has no recipes.",
							assetName.c_str(), pb.displayName.c_str(), entry.collection->GetName().c_str());
						continue;
					}
					LOG_TRACE("CodexRecipes: [building] %s ('%s') - key '%s', tier %d, %d recipe(s).",
						assetName.c_str(), pb.displayName.c_str(), pb.key.c_str(), pb.tier, static_cast<int>(pb.recipes.size()));
					parsed.push_back(std::move(pb));
				}

				std::unordered_map<std::string, std::string> tierOneNameByKey;
				for (const ParsedBuilding& pb : parsed)
				{
					if (pb.tier == 1)
						tierOneNameByKey.emplace(pb.key, pb.displayName);
				}

				// groupName -> tier -> recipes (deduped, in first-seen order).
				// Keyed by display name too, so e.g. two different "Food
				// Processor" assets end up as one entry in the browser.
				std::map<std::string, std::map<int, std::vector<SDK::UCrItemRecipeData*>>> grouped;
				std::map<std::string, std::multimap<int, std::string>> goToKeys; // groupName -> tier -> key
				for (const ParsedBuilding& pb : parsed)
				{
					auto nameIt = tierOneNameByKey.find(pb.key);
					const std::string groupName = nameIt != tierOneNameByKey.end()
						? nameIt->second
						: StripTierFromDisplayName(pb.displayName);

					if (!pb.goToKey.empty() && pb.goToKey.size() < kBuildingGoToKeyChars)
						goToKeys[groupName].emplace(pb.tier, pb.goToKey);

					std::vector<SDK::UCrItemRecipeData*>& tierRecipes = grouped[groupName][pb.tier];
					for (SDK::UCrItemRecipeData* recipe : pb.recipes)
					{
						if (std::find(tierRecipes.begin(), tierRecipes.end(), recipe) == tierRecipes.end())
							tierRecipes.push_back(recipe);
					}
				}

				std::unordered_map<SDK::UCrItemRecipeData*, size_t> recipeIndex;
				std::unordered_set<SDK::UCrItemRecipeData*> rejected;

				for (auto& [groupName, tiers] : grouped)
				{
					if (g_layoutRejected)
						break;
					BuildingGroup group;
					group.displayName = groupName;

					int keyCount = 0;
					for (const auto& [tier, key] : goToKeys[groupName])
					{
						const bool listed = std::any_of(group.goToKeys, group.goToKeys + keyCount,
							[&key](const char* other) { return key == other; });
						if (!listed && keyCount < kBuildingGoToKeys)
							strcpy_s(group.goToKeys[keyCount++], key.c_str());
					}

					for (auto& [tier, tierRecipes] : tiers)
					{
						if (g_layoutRejected)
							break;
						BuildingTier bt;
						bt.tier  = tier;
						bt.label = tiers.size() > 1
							? groupName + " (Tier " + std::to_string(tier) + ")"
							: groupName;

						for (SDK::UCrItemRecipeData* recipe : tierRecipes)
						{
							if (g_layoutRejected)
								break;
							if (rejected.count(recipe))
								continue;

							auto it = recipeIndex.find(recipe);
							if (it == recipeIndex.end())
							{
								RecipeInfo info;
								std::string reason;
								bool ok = false;
								try { ok = BuildRecipeInfo(recipe, info, reason); }
								catch (...) { ok = false; reason = "exception while building recipe info"; }
								if (!ok)
								{
									LOG_TRACE("CodexRecipes: [recipe] %s (in %s) - FILTERED: %s.",
										recipe->GetName().c_str(), bt.label.c_str(), reason.c_str());
									rejected.insert(recipe);
									continue;
								}
								LOG_TRACE("CodexRecipes: [recipe] %s (in %s) - KEPT as '%s' -> %dx %s, %d input(s).",
									recipe->GetName().c_str(), bt.label.c_str(), info.displayName.c_str(),
									info.output.count, info.output.uniqueItemName.c_str(), static_cast<int>(info.inputs.size()));
								it = recipeIndex.emplace(recipe, recipes.size()).first;
								recipes.push_back(std::move(info));
							}

							recipes[it->second].buildings.push_back({ groupName, tier, bt.label });
							bt.recipes.push_back(static_cast<void*>(recipe));
						}

						if (!bt.recipes.empty())
							group.tiers.push_back(std::move(bt));
					}

					if (!group.tiers.empty())
						groups.push_back(std::move(group));
				}

				for (RecipeInfo& info : recipes)
				{
					std::stable_sort(info.buildings.begin(), info.buildings.end(),
						[](const BuildingRef& a, const BuildingRef& b) { return a.tier < b.tier; });
					info.minTier      = info.buildings.front().tier;
					info.buildingName = info.buildings.front().label;
				}

				// Flag recipes whose name also appears at another tier (e.g.
				// Calcite Sheets in Fabricator Tier 1 and Tier 2) so lists can
				// label them "(Tier N)" to tell them apart.
				std::unordered_map<std::string, std::unordered_set<int>> tiersByName;
				for (const RecipeInfo& info : recipes)
					tiersByName[info.displayName].insert(info.minTier);
				for (RecipeInfo& info : recipes)
					info.hasTierVariants = tiersByName[info.displayName].size() > 1;

				LOG_INFO("CodexRecipes: resolved %d recipe(s) across %d building group(s); %d GameFeature-linked collection(s).",
					static_cast<int>(recipes.size()), static_cast<int>(groups.size()), linkedCount);
			}
			catch (...)
			{
				LOG_DEBUG("CodexRecipes: exception while resolving recipes.");
			}

			// A rejected layout ends the refresh in the same state as the feature
			// being off: no database, and the windows stay unavailable.
			if (g_layoutRejected)
			{
				g_catalogue.Publish(generation, nullptr);
				return;
			}

			std::sort(recipes.begin(), recipes.end(),
				[](const RecipeInfo& a, const RecipeInfo& b)
				{
					if (a.displayName != b.displayName)
						return a.displayName < b.displayName;
					return a.minTier < b.minTier;
				});

			// Recipes within each tier, sorted by display name for the browser.
			std::unordered_map<void*, const RecipeInfo*> byNative;
			for (const RecipeInfo& info : recipes)
				byNative.emplace(info.nativeRecipe, &info);

			for (BuildingGroup& group : groups)
			{
				for (BuildingTier& bt : group.tiers)
				{
					std::stable_sort(bt.recipes.begin(), bt.recipes.end(),
						[&](void* a, void* b) { return byNative[a]->displayName < byNative[b]->displayName; });
				}
			}

			g_catalogue.Publish(generation, MakeCatalogue(std::move(recipes), std::move(groups)));
		}
	}

	void Init(IPluginSelf* /*self*/)
	{
	}

	void Shutdown()
	{
		g_catalogue.Clear();
	}

	void OnSessionLoaded()
	{
		IPluginHooks* hooks = GetHooks();
		if (!hooks || !hooks->Engine)
			return;

		hooks->Engine->PostToGameThread(&RefreshRecipesOnGameThread, reinterpret_cast<void*>(g_catalogue.Begin()));
	}

	bool IsReady()
	{
		return g_catalogue.Get() != nullptr;
	}

	std::shared_ptr<const Catalogue> GetCatalogue()
	{
		return g_catalogue.Get();
	}

	bool FindProducerOfItem(const std::string& uniqueItemName, RecipeInfo& outRecipe)
	{
		const std::shared_ptr<const Catalogue> catalogue = g_catalogue.Get();
		const RecipeInfo* producer = catalogue ? catalogue->Producer(uniqueItemName) : nullptr;
		if (!producer)
			return false;
		outRecipe = *producer;
		return true;
	}

	std::vector<RecipeInfo> FindConsumersOfItem(const std::string& uniqueItemName)
	{
		std::vector<RecipeInfo> result;
		const std::shared_ptr<const Catalogue> catalogue = g_catalogue.Get();
		if (uniqueItemName.empty() || !catalogue)
			return result;

		for (const RecipeInfo& recipe : catalogue->recipes)
		{
			for (const RecipeItemRef& input : recipe.inputs)
			{
				if (input.uniqueItemName == uniqueItemName)
				{
					result.push_back(recipe);
					break;
				}
			}
		}
		return result;
	}

	std::shared_ptr<const RecipeInfo> FindByNativeRecipe(void* nativeRecipe)
	{
		const std::shared_ptr<const Catalogue> catalogue = g_catalogue.Get();
		const RecipeInfo* recipe = catalogue ? catalogue->Native(nativeRecipe) : nullptr;
		if (!recipe)
			return nullptr;
		return std::shared_ptr<const RecipeInfo>(catalogue, recipe);
	}

	bool FindByKey(const std::string& key, RecipeInfo& outRecipe)
	{
		const std::shared_ptr<const Catalogue> catalogue = g_catalogue.Get();
		if (key.empty() || !catalogue)
			return false;

		const RecipeInfo* recipe = catalogue->Key(key);
		if (!recipe)
			return false;
		outRecipe = *recipe;
		return true;
	}
}
