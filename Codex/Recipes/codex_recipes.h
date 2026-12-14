#pragma once

#include "UI/pin_layout.h"

#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

struct IPluginSelf;

// Recipe database for the Codex search/detail UI.
//
// Built once per session from the crafting buildings themselves: every
// building's UCrItemRecipeCollection, plus any collections GameFeature
// plugins have linked onto it at runtime (UCrItemRecipeCollectionSubsystem).
// Gated to only run once the player is in the ChimeraMain world, since the
// recipe-owner / technology-keeper actors that list the buildings only exist
// once a save is loaded.
namespace CodexRecipes
{
	// One ingredient/output line within a recipe.
	struct RecipeItemRef
	{
		// The item's key (CodexFields::ItemKeyOf): its unique name, or its asset
		// name where the game leaves that unset. Empty when there is no item.
		std::string uniqueItemName;
		std::string displayName;
		int32_t     count = 0;
		uint32_t    itemImage = 0; // the image library's id for the item (CodexIcons::ItemImage); 0 if none

		bool HasItem() const { return !uniqueItemName.empty(); }
	};

	// A building that crafts a given recipe - enough to find it again in
	// the building browser (Catalogue::groups) by name + tier.
	struct BuildingRef
	{
		std::string groupName; // BuildingGroup::displayName, e.g. "Fabricator"
		int         tier = 1;
		std::string label;     // BuildingTier::label, e.g. "Fabricator (Tier 2)"
	};

	struct RecipeInfo
	{
		void*       nativeRecipe = nullptr; // SDK::UCrItemRecipeData* identity key - good for one scan; a rescan can give new objects, so keep `key` and look it up again
		std::string key;                    // the recipe asset's name: stable across sessions and game updates, unlike nativeRecipe
		std::string displayName;
		std::string searchName;             // displayName in lower case, set by MakeCatalogue
		std::string buildingName;           // label of the lowest-tier building that crafts this recipe
		std::vector<BuildingRef> buildings; // every building that crafts it, lowest tier first
		int         minTier = 1;            // lowest building tier that crafts this recipe
		bool        hasTierVariants = false; // another recipe shares this display name at a different minTier
		float       buildTimeSeconds = 0.0f;
		float       outputsPerMinute = 0.0f; // (output.count / buildTimeSeconds) * 60, or 0 if buildTimeSeconds <= 0
		RecipeItemRef        output;
		std::vector<RecipeItemRef> inputs;
	};

	// One tier of a building (e.g. Fabricator Tier 2) and the recipes it
	// can craft, sorted by display name.
	struct BuildingTier
	{
		int                tier = 1;
		std::string        label;       // "Fabricator (Tier 2)", or just the name if the group has one tier
		std::vector<void*> recipes;     // RecipeInfo::nativeRecipe keys
	};

	// How many of a group's buildings Go to item is asked about, and the room
	// for one of its keys.
	constexpr int kBuildingGoToKeys = 4;
	constexpr int kBuildingGoToKeyChars = 96;

	// Every tier of one building, e.g. "Fabricator" -> { Tier 1, Tier 2 }.
	struct BuildingGroup
	{
		std::string               displayName;
		std::string               searchName; // displayName in lower case, set by MakeCatalogue
		std::vector<BuildingTier> tiers; // ascending by tier
		// Go to item's keys for the group's buildings, lowest tier first; the
		// unused ones are empty.
		char goToKeys[kBuildingGoToKeys][kBuildingGoToKeyChars] = {};
	};

	// Everything one scan found, with the indexes search reads. Built once by
	// MakeCatalogue and never changed, so any thread can read it while it holds
	// the pointer.
	struct Catalogue
	{
		Catalogue() = default;
		Catalogue(const Catalogue&) = delete; // the indexes point into it
		Catalogue& operator=(const Catalogue&) = delete;

		std::vector<RecipeInfo>    recipes; // sorted by display name
		std::vector<BuildingGroup> groups;  // sorted by display name

		std::vector<const RecipeInfo*>    recipeRows; // every recipe, in order
		std::vector<const BuildingGroup*> groupRows;  // every group, in order
		// By output item key: of the recipes that make it, the first of the
		// lowest tier.
		std::unordered_map<std::string, const RecipeInfo*> producers;

		// By RecipeInfo::nativeRecipe; the first in order, should two share one.
		std::unordered_map<const void*, const RecipeInfo*> natives;

		const RecipeInfo* Native(const void* nativeRecipe) const
		{
			const auto found = natives.find(nativeRecipe);
			return found == natives.end() ? nullptr : found->second;
		}

		// By RecipeInfo::key in lower case (a key is a game name, so its case does
		// not count); the first in order, should two share one.
		std::unordered_map<std::string, const RecipeInfo*> keys;

		const RecipeInfo* Key(const std::string& key) const
		{
			const auto found = keys.find(CodexSearchRows::ToLower(key));
			return found == keys.end() ? nullptr : found->second;
		}

		const RecipeInfo* Producer(const std::string& uniqueItemName) const
		{
			const auto found = producers.find(uniqueItemName);
			return found == producers.end() ? nullptr : found->second;
		}
	};

	inline std::shared_ptr<const Catalogue> MakeCatalogue(std::vector<RecipeInfo> recipes,
		std::vector<BuildingGroup> groups)
	{
		auto catalogue = std::make_shared<Catalogue>();
		catalogue->recipes = std::move(recipes);
		catalogue->groups = std::move(groups);
		for (RecipeInfo& recipe : catalogue->recipes)
		{
			recipe.searchName = CodexSearchRows::ToLower(recipe.displayName);
			catalogue->recipeRows.push_back(&recipe);
			if (recipe.nativeRecipe)
				catalogue->natives.emplace(recipe.nativeRecipe, &recipe);
			if (!recipe.key.empty())
				catalogue->keys.emplace(CodexSearchRows::ToLower(recipe.key), &recipe);
			if (!recipe.output.HasItem())
				continue;
			const RecipeInfo*& producer = catalogue->producers[recipe.output.uniqueItemName];
			if (!producer || recipe.minTier < producer->minTier)
				producer = &recipe;
		}
		for (BuildingGroup& group : catalogue->groups)
		{
			group.searchName = CodexSearchRows::ToLower(group.displayName);
			catalogue->groupRows.push_back(&group);
		}
		return catalogue;
	}

	// Holds the current catalogue; the newest build wins. Begin starts a build,
	// and only the last one started can still publish. Safe from any thread.
	class CatalogueSlot
	{
	public:
		uintptr_t Begin()
		{
			std::lock_guard<std::mutex> lock(m_mutex);
			return ++m_generation;
		}

		bool IsCurrent(uintptr_t generation) const
		{
			std::lock_guard<std::mutex> lock(m_mutex);
			return generation == m_generation;
		}

		// False, and nothing changes, for a build that is no longer the newest.
		// A null catalogue takes the current one away.
		bool Publish(uintptr_t generation, std::shared_ptr<const Catalogue> catalogue)
		{
			std::lock_guard<std::mutex> lock(m_mutex);
			if (generation != m_generation)
				return false;
			m_catalogue.swap(catalogue);
			return true;
		}

		// Drops the catalogue and every build still on its way.
		void Clear()
		{
			std::lock_guard<std::mutex> lock(m_mutex);
			++m_generation;
			m_catalogue.reset();
		}

		std::shared_ptr<const Catalogue> Get() const
		{
			std::lock_guard<std::mutex> lock(m_mutex);
			return m_catalogue;
		}

	private:
		mutable std::mutex               m_mutex;
		std::shared_ptr<const Catalogue> m_catalogue;
		uintptr_t                        m_generation = 0;
	};

	void Init(IPluginSelf* self);
	void Shutdown();

	// Fires when a save/session finishes loading - (re)scans recipes and
	// their building associations if in the ChimeraMain world. Safe to call
	// at any time; a no-op outside ChimeraMain.
	void OnSessionLoaded();

	// True once at least one successful scan has completed this session.
	bool IsReady();

	// The current catalogue: every known recipe, and every crafting building
	// grouped by tier. Null until a scan has completed. Safe to call from the
	// render thread; nothing is copied.
	std::shared_ptr<const Catalogue> GetCatalogue();

	// Finds the recipe whose output item matches uniqueItemName, preferring
	// the one made in the lowest-tier building if several produce it.
	// Returns false if none found.
	bool FindProducerOfItem(const std::string& uniqueItemName, RecipeInfo& outRecipe);

	// Finds every recipe that lists uniqueItemName among its inputs, sorted
	// by display name. Used to show "what uses this?" when clicking an
	// output item in the detail window.
	std::vector<RecipeInfo> FindConsumersOfItem(const std::string& uniqueItemName);

	// Finds a recipe by its native identity pointer (RecipeInfo::nativeRecipe),
	// without copying it: the result keeps its catalogue alive. Null if none.
	// Don't keep it past the frame, or a rescan's results are missed.
	std::shared_ptr<const RecipeInfo> FindByNativeRecipe(void* nativeRecipe);

	// Finds a recipe by its asset name (RecipeInfo::key), as saved between sessions.
	bool FindByKey(const std::string& key, RecipeInfo& outRecipe);
}
