# Changelog

All notable changes to **`mod-class-balancing`** will be documented in this file.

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