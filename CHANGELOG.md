# Changelog

All notable changes to **`mod-class-balancing`** will be documented in this file.

## \[v1.2.0\] - 2027-01-02 — Global Class Multipliers, Live RAM Spell Editor, Thread-Safety & 6-Tab `ClassBalancingTooltip` Control Panel

### Added

* **Global Per-Class Multipliers (Players, Playerbots & Pets Only — Never NPCs):**
  * Added 4 independent global multipliers (`Melee`, `Direct`, `Dot`, `Heal`, defaulting to `1.0`) for each of the 10 classes in `mod_class_balancing.conf.dist` (`ClassBalancing.Class.<Class>.<Stat>`) and live in RAM via `.cb class <class|all> <melee|direct|dot|heal|all|reset> [mult]`.
  * Added `UnitScript::ModifyMeleeDamage` hook (`ApplyMeleeDamageHooks`) for white melee auto-attacks, guarded by a zero-overhead atomic fast-path (`_hasAnyClassMult`) when all classes remain at `1.0`.
* **Live RAM Spell Editor & Profile Saving (Zero Alt-Tab Balancing):**
  * `.cb set <spellId> <key|reset> [expr]` — applies or resets spell/proc/coefficient edits live in RAM with instant NPC guard recalculation and addon tooltip broadcast.
  * `.cb resetlive` — clears all unsaved live RAM spell overrides and reloads base/profile `.ini` files.
  * `.cb save [profileName]` — exports active live RAM spell edits cleanly to `<ConfigDir>/profiles/<profileName>.ini` on demand.
  * `.cb toggle` & `.cb opt <protectnpcs|forceplayersonly|debuglog> [on|off|toggle]` — live RAM toggles for core module switches without editing `mod_class_balancing.conf`.
* **Overhauled 6-Tab `ClassBalancingTooltip` v1.2.0 (`540 × 560` — Zero Contractions, Zero Overflow):**
  * **Item & Trinket Tooltip Support (`OnTooltipSetItem`):** Displays `[Class Balancing]` blocks directly on modified trinkets, weapons, and gear items alongside Spellbook, Action Bars, Macros, Chat Links, Talents, Glyphs, and Auras.
  * **`Overview` (`/cb`):** Live module status card (Active Profile, Synced Spells, Patched Fields, Unsaved Live Edits, Last Cast Spell), 1-click **Profile Switcher**, live admin switches (`Module`, `Protect NPCs`, `Force Players Only`, `Debug Log`), and quick actions.
  * **`Classes` (`/cb classes`):** Color-coded 10-class table for live `Melee / Direct / DoT / Heal` multiplier tuning with per-class and global `Reset` buttons.
  * **`Spell Editor` (`/cb edit`):** Live RAM editor with **`Use Last Cast Spell`** (auto-captured via `UNIT_SPELLCAST_SENT`), 15-field selector grid, quick expression pills (`*0.5` to `+1`), `Apply Live in RAM`, `Mark PlayersOnly`, `Reset Spell`, and **`Save to Profile`**.
  * **`Inspector` (`/cb inspect <spellId>`):** Live in-window viewer for `.cb inspect` output (`INSP|` protocol) with `Inspect Last Cast` and `Edit Spell` shortcuts.
  * **`Modified` (`/cb list`):** Paginated, searchable browser of all currently modified spells (hover for full tooltip, `Shift+Click` to link in chat, click to open in Editor).
  * **`Options` (`/cb options`) & Draggable Minimap Button (`135°`):** Independent toggles for spell/item tooltips, Minimap button (Left-Click = panel, Right-Click = `.cb reload`), and synchronized `Interface → AddOns → Class Balancing` panel.

### Fixed & Improved

* **Thread-Safety (`std::shared_mutex`):** Guarded all live config, rule, compensation, and subscriber maps with reader/writer locking while keeping network packet sends and filesystem scans strictly outside locks.
* **Portable SFINAE Playerbot Detection (`IsBotSessionSafe`) & Logout Cleanup:** Detects `IsHeadless()` / `IsBot()` across all AzerothCore / `mod-playerbots` forks and unregisters disconnected addon subscribers cleanly in `ClassBalancingPlayerScript::OnPlayerLogout`.

## \[v1.1.0\] - 2026-12-30

### Added

* **Switchable Balancing Profiles (`.cb profile [name|off|list]` & `ClassBalancing.ActiveProfile`):**
  * Store custom balancing presets (single `.ini` files or multi-file folders) inside `<ConfigDir>/profiles/` while keeping exported class/item files untouched as a read-only catalogue.
  * Switch profiles live in-game with `.cb profile <name>` (or disable with `.cb profile off`) with instant `ClassBalancingTooltip` synchronization and zero risk of losing custom edits on `.cb export force`.
* **Automatic Item `.ini` Export (`items/` subfolder):**
  * `items/item_sets.ini` — Tier, dungeon, and PvP set bonuses from `ItemSet.dbc` with `(2pc)` / `(4pc)` tags.
  * `items/trinkets.ini` — Equip procs, On-Use effects, and Chance-on-Hit spells from trinkets.
  * `items/weapons_and_gear_procs.ini` — Chance-on-Hit, On-Use, and triggered Equip spells from weapons, relics/librams/idols/totems/sigils, and armor.
* **Automatic Client Cooldown Reset for 0s Cooldowns:** Added `ApplyCooldownResetHook` and a 50ms delayed `ClearClientCooldownEvent` (`SpellHistory::ResetCooldown` + `SMSG_CLEAR_COOLDOWN`) so spells with `Cooldown` or `CategoryCooldown` reduced to `0 ms` (such as *Thunderstorm*) unlock immediately on the 3.3.5a client without MPQ patches.
* **Note Truncation & Trigger Helpers in Exporter:** Added `GetItemTriggerLabel`, `HasTriggeredChildSpell`, and note length capping in `AppendNote` to keep multi-item shared spells readable.

### Changed

* **Uncapped `ProcChance`:** Removed the `100%` clamp in `ClassBalancingMgr::ApplyOperation` so `ProcChance` can exceed `100%` (e.g., to compensate for *Chain Lightning* / *Lightning Overload* divisor penalties), and updated `InspectSpell` to display modified values above `100%`.
* **Documentation & Spell Discovery Guide:** Added the Catalogue + `profiles/` workflow, exact *Lightning Overload* triggered Spell IDs (`[45284]` and `[45297]`), clarified that proc versions of base spells live in `enchants_and_buffs.ini`, documented how to find proc Spell IDs via the Combat Log + **idTip** / **Wowhead**, and noted the 3.3.5a client limitation for Off-GCD spells.
* **Repository Addon Path:** Standardized the bundled client addon folder to `addons/ClassBalancingTooltip/`.

### Fixed

* **Exporter Compilation & Namespace Layout:** Fixed `ItemSetEntry` index usage (`i` instead of `itemSet->id`), included `ItemTemplate.h`, and ensured `AppendNote` / helper functions sit outside `WriteIniFile` with the anonymous namespace properly closed before `ExportAllConfigs`.

## \[v1.0.0\] - 2026-12-30

### Added

* **Plug-and-Play RAM-Only Spell Balancing Engine:**
  * Live RAM patching of `SpellInfo` (`Effect0-2.BasePoints`, `Effect0-2.Amplitude`, `Cooldown`, `CategoryCooldown`, `ManaCost`, `ManaCostPct`, `ProcChance`, `StackAmount`), `SpellProcEntry` (`ProcChance`, `ProcsPerMinute`, `ProcCooldown` ICD in ms), and `SpellBonusEntry` (`SPCoeff.Direct`, `SPCoeff.Dot`, `APCoeff.Direct`, `APCoeff.Dot`).
  * Full backup and instant restoration (`RestoreAll()`) to native AzerothCore 3.3.5a values on `.cb reload`, `.reload config`, or when setting `ClassBalancing.Enable = 0`.
* **Player / Playerbot / Pet-Only Combat Hooks & NPC Protection:**
  * Automatic NPC counter-scaling guard (`ClassBalancing.ProtectNPCs = 1`) to keep world/dungeon/raid NPCs and `mod-global-scaling` encounters untouched when player spells are modified in RAM.
  * Per-spell `PlayersOnly = true` and global `ClassBalancing.ForcePlayersOnly` support.
  * Dedicated Player/Bot/Pet-only combat hook keys: `DamageMod`, `DirectDamageMod`, `DotDamageMod`, `HealMod`, `Duration` (via `SpellSC::OnCalcMaxDuration`), `ExtraCasts` (up to `+20` free extra casts/hits with anti-recursion guard via `SpellSC::OnSpellCast`), and dynamic SP/AP coefficient fallback for spells missing from `spell_bonus_data`.
* **Comprehensive Per-Class `.ini` Exporter (`.cb export [force]`):**
  * Exports \~72 organized `.ini` files across all 10 classes: `base_spells.ini` (including Death Knight Runeforging), 3 `<spec>_talents.ini`, `glyphs.ini`, `enchants_and_buffs.ini` (weapon imbues, poisons, runeforges, hidden buffs & procs), `pets_and_summons.ini`, and Hunter pet talent trees (`ferocity_pet_talents.ini`, `tenacity_pet_talents.ini`, `cunning_pet_talents.ini`).
  * Recursive child spell discovery (up to 3 levels deep) for triggered spells and temporary weapon enchant passives (`SpellItemEnchantment.dbc`).
  * Automatic `[Main-Hand]`, `[Off-Hand]`, `[Ranged]`, and `[Passive]` context tags in exported spell headers, plus filtering of Blizzard's default `101%` non-proc placeholder.
* **In-Game GM & Player Commands (`.cb`):**
  * `.cb export [force]`, `.cb reload`, `.cb inspect <SpellID>`, and `.cb sync`.
* **Companion WoW 3.3.5a Lua Addon (`addons/ClassBalancingTooltip/`):**
  * Live `CHAT_MSG_ADDON` tooltip synchronization (strictly targeting real players who have the addon installed, with zero packets sent to `mod-playerbots`).
  * Displays a clean `[Class Balancing]` summary block below Blizzard's native tooltips across Spellbook, Action Bars, Macros, Chat Links, Talents (Player & Hunter Pet), Glyphs, and Buffs/Debuffs.
  * Client slash commands: `/cb`, `/cb sync`, and `/cb toggle`.