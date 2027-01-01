# Codex -- StarRupture Plugin

A StarRupture plugin built on the StarRupture ModLoader that adds an in-game recipe codex:
search any item or recipe and jump straight to a detail view of what it's crafted from and
what it produces.

**Target:** Game client only

**Requires:** ModLoader 1.24.0 or newer.

---

## Pins and game menus

- **Pin and open recipes from the game's own menus** <sup>[✦](#msantoro12)</sup> -- in the
  recipe station, the corporation terminal or a machine's menu, hover an item until the game
  shows its tooltip, then **right-click** to pin the recipe that makes it, or
  **Ctrl + right-click** to open it in the Planner. Inventory slots keep the game's own
  right-click.

<img src="images/codex-pin-from-menu.png" width="640" alt="The recipe station with the game's item tooltip open and four recipes pinned at the right edge of the screen">

- **Pins, your way** <sup>[✦](#msantoro12)</sup> -- pins are saved between sessions, tiled or
  cascaded from the right, left or top edge, and dragged where you want them. Click the X on a
  pin's title bar to unpin it. Pins can be moved and unpinned while the Esc menu or the Codex is
  open, or while the cursor is up in a game menu.

- **Collapse pins** <sup>[✦](#msantoro12)</sup> -- click the minimize button (a dash) left of the X on a pinned
  recipe to fold it down to its title bar; it becomes a down chevron (v) while collapsed, and clicking it again opens the pin. It eases open and shut in a
  fraction of a second, and each pin remembers its state between sessions. Hold **Ctrl** and
  "all" appears before the buttons: clicking a pin's X then closes every pin, and clicking the minimize button collapses
  every pin, or opens them all (a down chevron) when every pin is already collapsed.

- **Pins under menus and tucked** <sup>[✦](#msantoro12)</sup> -- while any game menu is open (the Escape menu, a machine's
  screen, the build menu and the rest), a small arrow button appears just above the top pinned
  card, or under the pins when there is no room above. It controls all pins together. The **double
  up arrow** tucks the pins into itself: each one shrinks into the button and disappears, so the
  menu underneath can be used. The arrow then turns into a **double down arrow**, which brings
  them back out the same way. The arrow always stays clickable. It shows in the build menu too,
  and whenever the pins' own buttons show: while the Codex or the mod loader menu is open, or
  while the mouse cursor is showing. While you are placing a building it stays hidden. Tucked pins stay tucked
  after the menu closes and on every other screen, and across a restart or RELOAD: they stay
  out of the way in gameplay until you expand them with the arrow or the tuck key. A pin
  you add with the Pin button while the pins are tucked is tucked with them; a right-click pin
  brings the pins back out. The first pin after none, and unpinning
  the last one, start the pins out again. `` Shift+` `` (the key above Tab) does the same as the arrow: it
  tucks all pins away and brings them back, also during play with the Codex closed. It does
  nothing with no pins or while you are typing. The arrow's tooltip shows the current key, and you
  can change it with `TuckKey` in Codex's config.

- **Icons come from the loader's image library** <sup>[✦](#msantoro12)</sup> -- item icons are
  drawn from the ModLoader's shared image library, which reads each one the first time it is
  shown and keeps a small copy for the session. Codex no longer loads or holds icons of its own,
  and does not hold the loading screen for them. A row whose icon is still loading keeps its
  place, so nothing moves when the icon appears. Item pictures in a recipe's details and in a building's
  recipe grid are bigger, about 40 px, and all item pictures grow with the mod loader's font setting.

- **Reads its game data from the version object map** <sup>[✦](#msantoro12)</sup> -- the sizes of
  the item and recipe data Codex reads, and where the recipe functions put their results, now come
  from the ModLoader (its version object map, the version map from here on) instead of being
  built into the plugin. If they can't be resolved or don't fit the game's recipe data, the recipe
  codex turns off and logs one line. The rest of the mod keeps running.


---

## Features

- **Recipe search** -- press the configurable keybind (default `N`) to open a search box,
  type an item, recipe or building name, then use `Up`/`Down` to pick a result and `Enter`
  to open it (the first result that has something to open is highlighted by default, and
  hovering such a row highlights it too; `Enter`'s highlight skips rows with no recipe).
  Close with `Esc`. The box opens centred; drag it anywhere and it opens there next time.
  It has a **Codex Search** header<sup>[✦](#msantoro12)</sup> and an X beside the field that
  clears what you typed. Drag a side edge or the corner grip to make it wider or narrower; its
  height follows what it shows, and it keeps the width for next time. A box that would run
  off the bottom of the screen stops there and scrolls.
- **Full Codex window** -- press `Shift+N` (configurable) to open the Codex straight to the
  last recipe you viewed, or the building browser if you haven't picked one yet.
- **Collapse the Codex window** <sup>[✦](#msantoro12)</sup> -- the button on its title bar shrinks it to the title bar and
  opens it again. `Esc` and the Codex key still close it while it is collapsed.
- **Stop `Esc` closing the Codex window** <sup>[✦](#msantoro12)</sup> -- turn `EscapeCloses` off
  and close the window with the Codex key or its X. While the window is open during gameplay,
  `Esc` still does not reach the game; over screens with a cursor it does. `Esc` still closes
  the search box.
- **Recipe detail window** -- shows a recipe's inputs and outputs side by side, each with
  icon, name, count, and craft rate (items/min). Click an input to jump to the recipe that
  produces it; click an output to see every recipe that consumes it. Click a building under
  "Made in" to browse everything that building makes. A recipe that a higher building tier
  also makes has a Tier 1 / Tier 2 tab; the tab picks which tier's recipe the page shows.<sup>[✦](#msantoro12)</sup>
- **Building browser** -- the Buildings tab lists every crafting building and the recipes it
  can produce. Tiered buildings are grouped under one name (e.g. "Fabricator") with a
  Tier 1 / Tier 2 tab for each tier. Click a recipe to open it, right-click to pin it.
- **Pinned recipes** -- pin up to 8 recipes to keep them on screen while you play. The first
  pin starts at the screen edge set by `PinLayout` (right, left or top) and the rest sit under
  it, set by `PinArrangement`: `Tile` (the default) lines them up edge to edge -- down a
  column for right and left, along a row for top, starting a new column or row at the screen
  margin when one fills -- with a gap between them that `PinSpacing` sets (1 to 50 screen pixels), and `Cascade`
  steps each one a title bar down and in. Pinned windows never block game input. While the
  Codex (`Shift+N`), the mod loader overlay (`F2`), the Escape menu or a game screen with the cursor is open, drag any
  pin and the whole group follows it; the move cursor shows where it can be grabbed while the Codex
  or the overlay is open (over the Escape menu the game's own cursor stays). Tile and
  Cascade each remember where you dropped the group, across sessions. Pressing and dragging
  any pin moves the whole group and keeps its layout. If you unpin the first pin, the next oldest becomes the first and takes its place. The
  recipe window's **Arrange pins** button forgets the dropped spot for the current arrangement
  and puts the pins back on the edge. Clicking a pin brings it to the front without moving
  anything. Set `PinGrouping` to `Ungrouped` and every pin is moved by hand on its own,
  and dragging one never moves another; a new pin appears where the arrangement would put it
  next to the last pin when that spot is free and on screen, else at the next free spot of the
  arrangement, else at the default spot. Switching to `Ungrouped` leaves every pin where it is;
  switching back to `Grouped` puts the rest back under the first pin, which stays where it is. Pins are saved as you pin and unpin them and come back at the next start, in the
  same order and at the same spots, once a save has finished loading and the recipe list is ready (a RELOAD of the
  plugin brings them back too). They are saved once for the game, not per save, because recipes are game-wide. A
  saved pin whose recipe the game doesn't have right now is kept and still uses a slot, and it comes back if the recipe does. Holding Ctrl and clicking a pin's X button removes these hidden pins too. If they fill all the slots, so no pin is on screen, the Recipe tab shows a **Close all pins** button (click it, then click again to confirm). Clicking a pin raises that window; unpinning a pin lets the others
  take its place in the stack, so the pin in front can change. With `PinCentering` on (the default) the group sits in the middle of its edge: across the top on `Top`, down the side on `Left` and `Right`, and it re-centers when a pin is added or removed. Dragging any pin then moves the group only toward or away from the edge, and Clear and the **Arrange pins** button put the group back on the edge, centered. Ungrouped pins are centered only when they are placed (a new pin, a layout switch, Arrange pins); a pin you dragged yourself stays where you put it, and after a restart saved spots count as placed by hand until Arrange pins. Changing `PinLayout` carries the pins over: Right to Left (and back) mirrors them at the same height and distance from the edge, switching to Top lines them up across the top, centered, and switching away from Top puts them at the new edge's default spot (centered along it when `PinCentering` is on). Pins that move on their own glide there in about a fifth of a second; a pin you are dragging never glides. Pins always stay fully on screen: a column or row that fills wraps to the side of the pins that has room, a cascade takes shorter steps when the first pin is near the bottom, and a saved spot is kept on screen when the resolution or window size changes. Use the X at the right end of a pin's title bar (shown while the Codex, the Escape menu or a game screen with the cursor is open) to unpin it. The minimize button left of the X collapses the pin to its title bar (the recipe name and the two buttons stay) and turns into a down chevron (v) while collapsed and opens it again over about a seventh of a second; the pin keeps its place in the stack and its width, and whether each pin is collapsed is saved with the pins. Holding Ctrl shows "all" before the buttons: clicking a pin's X then unpins every pin, and clicking the minimize button collapses every pin, or opens them all when every pin is already collapsed (the button shows a down chevron then).
- **Right-click to pin** -- right-click an item anywhere the Codex shows one (search results, a
  recipe's inputs and output, the "used in" list) to pin the recipe that makes it. In a pinned
  window, right-click an ingredient to pin its recipe too, so a production chain can be pinned
  step by step. It works wherever pins can be edited: with the Codex, the mod loader overlay (`F2`), the
  Escape menu or a game screen with the cursor open. An item whose recipe is already pinned is not added twice, and when all pin slots are in use nothing is
  added; the row's tooltip says which, and tucked pins come back out. Items nothing makes (raw resources) do nothing.
- **Pin from the game's menus** -- in the recipe station, the company delivery panel or a
  machine's menu, hover an item until the game shows its tooltip, then right-click
  (`GamePinKey`) to pin the recipe that makes it. The new pin appears with the others. Only
  the item in the open tooltip is pinned, so nothing happens without one. If it can't be pinned
  (no recipe makes it, it is already pinned, every slot is in use), a short note by the cursor says why. It does nothing on
  an inventory slot's tooltip (your own inventory, or the one shown beside a machine), where
  right-click is the game's own action.
- **Open in Planner from the game's menus** -- on the same tooltips, **Ctrl + right-click**
  (`GamePlannerKey`) opens the production planner for that item, exactly as the Planner button
  does (it uses the `Planner` choice). The same rules as the pin apply: only items a recipe
  makes, and not on inventory slots. A plain right-click still pins and does not also open the
  planner. Leave `GamePlannerKey` blank in Codex's settings file to turn the planner key off.
- **Edit pins in the game's screens** -- pinned windows are clickable and draggable with the
  Codex or the Escape menu open, and while a game screen
  shows the mouse cursor: a machine's menu, the recipe station, the corporation terminal and
  the inventory. Click a pin's X to unpin it or drag a pin to move it there; a click on a pin
  is taken by the pin, and every other click goes to the game as before.
- **Planner** -- pins and recipe cards open straight in a production planner: the recipe tab and
  every pinned window (while the Codex, the Escape menu or a game screen with the cursor is open,
  like Open) have a **Planner** button that opens it in your browser, set to the recipe's output.
  Choose the planner with `Planner`:
  - [StarRupture Planner](https://starrupture.goodstuff.software/) (the default) adds the item at one machine's output
  - [starruptureplanner.com](https://starruptureplanner.com/) opens its calculator for the item, or the item's own page for items its calculator has no recipe for
  - [starrupturecalc.com](https://www.starrupturecalc.com/) opens its calculator for the item
  - [starrupture-planner.com](https://www.starrupture-planner.com/) opens its planner page (it has no item link)

  Items a planner does not list open it without an item. To add your own planner, set `Planner`
  to `Custom` and give `CustomUrlTemplate` an address with `{item}`, `{name}` or `{game}`.
- **Go** -- the recipe tab has a **Go** button that shows where the recipe's item is produced. It needs the [Go to item](https://github.com/StarRupture-ModLoader/StarRupture-Plugin-GoToItem) plugin, version 0.1.0 or newer; the button only shows when that plugin is installed, turned on and can look the item up.
- **One row per item in search** -- an item that two building tiers make is listed once.
- **Best matches first** -- the names Codex matches itself list the closest first: the exact name, then names that start with what you typed, then names with a word that does. Several words can go in any order.
- **Track from search** -- with [Go to item](https://github.com/StarRupture-ModLoader/StarRupture-Plugin-GoToItem) 0.1.0 or newer installed, items in the search menu show the same list as Go to item's own search: tick a box to start tracking an item, untick it to stop, and see how far away it is. A tracked row shows its nearest location and a **Locations** button that opens the list of places. A building only gets a box once Go to item finds it on the in-game map, which can take a second or two. On a dedicated server you may need to open the in-game map once first. Without Go to item, Codex works as before: search has no boxes, distances or locations, and the recipe tab has no Go button.

<img src="images/codex-pinned-cards.png" width="300" alt="Pinned recipe cards at the screen edge, each with Open and Planner buttons">
<img src="images/codex-launch-planner.png" width="420" alt="The Codex recipe tab for Nanofiber with the Launch planner button">

- **Configurable** -- enable/disable the plugin, rebind the keys and choose the pin layout
  from the mod loader's config page or config file. `Planner`, `PinLayout`, `PinArrangement`
  and `PinGrouping` are dropdowns there.

## Configuration

Settings are written to the plugin's config file on first run and can be edited there.

<img src="images/config-tab.png" width="640" alt="The mod loader's Config tab with Codex selected: dropdowns for the pin settings, the Saved state row and the Planner dropdown">

On the mod loader's config page, `Planner`, `PinLayout`, `PinArrangement` and `PinGrouping` are dropdowns. The search
box's position and width and the pin positions have no field: the **Saved state** row at the end of the `Menu`
section has a **Clear** button that puts the search box back in the centre at its default width and the pins back
on their edge at once, even with the search box open. The saved pins are not touched, so they
still come back at the next start; only pinning and unpinning change them. The button counts the saved pins like any other saved value, so it can look enabled when only they differ from their defaults; pressing it then changes nothing. Values already in your config file
keep working, and choices match ignoring case. The dropdowns and the hidden entries are drawn by the mod loader's config page.


| Section | Key | Default | Description |
| --- | --- | --- | --- |
| `General` | `Enabled` | `true` | Enable or disable Codex |
| `Menu` | `SearchKey` | `N` | Key to open the recipe search box |
| `Menu` | `CodexKey` | `Shift+N` | Key to open (or close) the full Codex window |
| `Menu` | `TuckKey` | `Shift+Tilde` | Key that tucks all pins away or brings them back (`Tilde` is the key above Tab) |
| `Menu` | `EscapeCloses` | `true` | Whether `Esc` closes the full Codex window. `Esc` always closes the search box |
| `Menu` | `GamePinKey` | `RightMouseButton` | Key that pins the item in the game's open item tooltip (recipe station, delivery panel, machine menus) |
| `Menu` | `GamePlannerKey` | `Ctrl+RightMouseButton` | Key that opens the planner for the item in the game's open item tooltip, the same page as the Planner button |
| `Menu` | `PinLayout` | `Right` | Screen edge pinned recipes start from: `Right`, `Left` or `Top` (dropdown) |
| `Menu` | `PinArrangement` | `Tile` | How pins sit under the first one: `Tile` or `Cascade` (dropdown) |
| `Menu` | `PinGrouping` | `Grouped` | Whether pins move together under the first one or each on its own: `Grouped` or `Ungrouped` (dropdown) |
| `Menu` | `PinSpacing` | `6` | Space between tiled pins, 1 to 50 screen pixels (a slider with a number box on the config page; not scaled by the font or UI scale). Replaces the old on/off `PinGap`, which is no longer read |
| `Menu` | `PinCentering` | `true` | Keep the pinned recipes centered along their edge: left to right on Top, top to bottom on Left and Right. On: the group re-centers when a pin is added or removed, and dragging any pin moves the group only toward or away from the edge. Off: drag it anywhere. Ungrouped, it only places a pin or the whole set when you pin, change the layout, or press Arrange pins; it never moves a pin you placed by hand |
| `Menu` | `SearchBoxX` | `-1` | Search box horizontal centre as a fraction of the screen width (`-1` = centred). Set by dragging the box. No field on the config page; Clear resets it |
| `Menu` | `SearchBoxWidth` | `-1` | Search box width before text scaling (`-1` = default). Set by resizing the box. No field on the config page; Clear resets it |
| `Menu` | `SearchBoxY` | `-1` | Search box top edge as a fraction of the screen height (`-1` = centred). Set by dragging the box. No field on the config page; Clear resets it |
| `Planner` | `Planner` | `StarRupture Planner` | Planner the Planner button opens: `StarRupture Planner`, `starruptureplanner.com`, `starrupturecalc.com`, `starrupture-planner.com` or `Custom` (dropdown) |
| `Planner` | `CustomUrlTemplate` | (empty) | Address used when `Planner` is `Custom`. `{item}` becomes the StarRupture Planner's item id, `{name}` the item's display name and `{game}` the game's internal item name, all URL-encoded, e.g. `https://example.com/plan?item={item}` |
| `Menu` | `PinTileOffset` | empty | Where the first pin was last dropped while tiling, as an `x,y` screen fraction. Set by dragging it. No field on the config page; Clear resets it |
| `Menu` | `PinFreeOffsets` | empty | Where each pin was last placed while ungrouped, as `x,y` screen fractions separated by `;`, in pin order. Set by dragging a pin or pinning one; the first pin's spot is used again for the next first pin. No field on the config page; Clear resets it and puts the pins where they would go if just pinned |
| `Menu` | `PinCollapsed` | empty | Which pinned recipes are collapsed to their title bar: one `1` (collapsed) or `0` per pin, in pin order (empty = none). Written when a pin is collapsed, opened, pinned or unpinned. No field on the config page; Clear leaves it alone |
| `Menu` | `PinsTucked` | empty | Whether the pins are tucked into the pin layer arrow: `1` (tucked) or `0` (empty = not tucked). Written only when the tuck changes; read once at start. No field on the config page; Clear leaves it alone |
| `Menu` | `PinnedRecipe1` to `PinnedRecipe8` | empty | The asset name of each pinned recipe, one entry per pin, in pin order (empty = no pin in that slot). Written when a recipe is pinned or unpinned, and read once a save has finished loading to pin them again. One entry each because the config page keeps up to 255 characters per value, which eight long names in a single value could overrun. Saved for the game, not per save. No field on the config page; Clear leaves them alone and the pins stay up |
| `Menu` | `PinnedRecipes` | empty | Old single-value save of the pinned recipes, from earlier test builds. Read once at start to copy its pins to `PinnedRecipe1` to `PinnedRecipe8`, then emptied; unused afterwards |
| `Menu` | `PinCascadeOffset` | empty | Where the first pin was last dropped while cascading, as an `x,y` screen fraction. Set by dragging it. No field on the config page; Clear resets it |

---

## Building

Put the plugin next to `StarRupture-Plugin-SDK` and clone both with `--recursive`, so the game SDK submodules come along:

```
git clone --recursive https://github.com/StarRupture-ModLoader/StarRupture-Plugin-SDK.git
git clone --recursive https://github.com/StarRupture-ModLoader/StarRupture-Plugin-Codex.git
```

```
<parent folder>/
├── StarRupture-Plugin-SDK/
└── StarRupture-Plugin-Codex/
```

The game SDK comes from this plugin's own `StarRupture SDK` submodule when it has one, otherwise from the Plugin SDK's. To build against other folders, pass `/p:PluginSDKInclude=...` and `/p:GameSDKRoot=...` to msbuild.

Then:

1. Open `StarRupture-Plugin-Codex.sln` in Visual Studio 2022
2. Build the `Client Release` configuration (x64)
3. The output DLL is written to `build\Client Release\Plugins\Codex.dll`
4. Drop it into `Binaries\Win64\Plugins\` alongside `dwmapi.dll` and launch the game

See [PluginDevelopment.md](PluginDevelopment.md) for the full plugin API reference.

## Reporting Bugs

Found a bug? [Report it on GitHub](https://github.com/StarRupture-ModLoader/StarRupture-Plugin-Codex/issues) and attach your `ModLoader.log` (in `<game>\StarRupture\Binaries\Win64\ModLoader\Logs\`).

## Credits

Original mod by [@AlienXAXS](https://github.com/AlienXAXS).

Maintained by [@msantoro12](https://github.com/msantoro12).

Contributors:

- <a id="msantoro12"></a><sup>✦</sup> [@msantoro12](https://github.com/msantoro12), creator of [StarRupture Planner](https://starrupture.goodstuff.software)
