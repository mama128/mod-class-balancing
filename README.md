# mod-class-balancing (AzerothCore 3.3.5a)

![mod-class-balancing](https://raw.githubusercontent.com/mama128/mod-class-balancing/main/banner.png)

**`mod-class-balancing`** is a 100% plug-and-play, in-memory C++ module for **AzerothCore 3.3.5a (Wrath of the Lich King)** that lets you tune **every class spell, talent, glyph, weapon imbue, poison, runeforge, item set bonus, trinket, gear proc, internal cooldown (ICD), SP/AP coefficient, aura duration, and pet/totem/summon ability** directly from clean `.ini` files — with **live hot-reloading (`.cb reload`), switchable balancing profiles (`.cb profile`), and zero server core, database, or client MPQ modifications**.

It also ships with an **optional (but strongly recommended) Lua client addon (`addons/ClassBalancingTooltip/` v1.2.0)** that syncs in real time via `CHAT_MSG_ADDON` (prefix `MCB`, zero packets sent to Playerbots) to display server-side changes directly inside **spell, talent, glyph, aura, and item/trinket tooltips**, and provides a full **6-tab Control Panel (`/cb`, `540 × 560`)** with a 1-click **Profile Switcher**, **10-Class Global Multipliers**, a **Live RAM Spell Editor** (`Use Last Cast Spell` + `Save to Profile`), an in-window **Spell Inspector**, and a searchable **Modified Spells Browser**.

> **Want to scale enemy levels, stats, quest XP, and loot money across Vanilla, TBC, and WotLK (with Overworld promotion & an optional live-tuning UI addon)?** Check out **[mod-global-scaling](https://github.com/mama128/mod-global-scaling)**.
>
> **Want scaled creatures, dungeons, raids, quests, and chests to also drop level-appropriate equipment (with optional Personal Loot, boss emblems & UI addon)?** Check out **[mod-global-scaling-loot](https://github.com/mama128/mod-global-scaling-loot)**.
>
> **Want dynamic Overworld Zone Objectives, Wanted Bounty Hunts (with live compass radar), Dungeon/Raid Objectives, Daily Contracts, and Streak rewards (with an optional live-tuning UI addon)?** Check out **[mod-global-scaling-objectives](https://github.com/mama128/mod-global-scaling-objectives)**.
>
> **Want to add Mythic+-style Dungeon/Raid Affixes, Vanilla/TBC immunity fixes, custom boss spells, or RAM-only RP overhauls (with an optional live-tuning UI addon)?** Check out **[mod-epic-bosses](https://github.com/mama128/mod-epic-bosses)**.

> 📋 **Recent Changes:** See [CHANGELOG.md](CHANGELOG.md) for the full version history.

---

## 🛡️ Non-Intrusive & Plug-and-Play Architecture

* **Zero Server Core, SQL, or Client MPQ Modifications:** Nothing is written to your `acore_world` database (`spell_bonus_data`, `spell_proc`, etc.) and no custom client `.dbc` / MPQ patches are required. Everything runs purely in server memory (RAM) via AzerothCore C++ hooks.
* **Full Reversibility (Instant Return to Native 3.3.5a):** Setting `ClassBalancing.Enable = 0` in `mod_class_balancing.conf` and running `.reload config` (or `.cb reload`) immediately restores every patched `SpellInfo`, `SpellProcEntry`, and `SpellBonusEntry` back to its cached native AzerothCore 3.3.5a values, clears all hooks, and clears the client addon tooltips in real time.
* **Automatic NPC & `mod-global-scaling` Protection (`ProtectNPCs = 1`):** When you buff a player spell in RAM, any NPC or boss sharing that Spell ID is automatically counter-scaled back to its exact native 3.3.5a / `mod-global-scaling` damage and healing values. You can also isolate any spell strictly to **Players, Playerbots, and Player-owned Pets/Totems** using `PlayersOnly = true` or `ClassBalancing.ForcePlayersOnly = 1`.
* **Playerbot-Safe (`mod-playerbots`):** All combat hooks (`PlayersOnly`, `DirectDamageMod`, `DotDamageMod`, `HealMod`, `Duration`, `ExtraCasts`, and dynamic SP/AP coefficients) automatically apply to Players, Playerbots, and Player-owned Pets/Totems/Guardians, while the Lua tooltip sync strictly targets real human players who have the addon installed (**zero packets sent to Playerbots**).

---

## ✨ Key Features

* **Automatic Per-Class & Item `.ini` Exporter (`.cb export`):** Generates \~75 neatly organized, commented `.ini` files across all 10 classes (`base_spells.ini`, 3 `<spec>_talents.ini`, `glyphs.ini`, `enchants_and_buffs.ini`, `pets_and_summons.ini`, plus Hunter Ferocity/Tenacity/Cunning pet talent trees) **plus an `items/` subfolder** (`item_sets.ini`, `trinkets.ini`, `weapons_and_gear_procs.ini`), with automatic `[Main-Hand]`, `[Off-Hand]`, `[Ranged]`, and `[Passive]` context tags.
* **Global Per-Class Multipliers (v1.2.0 — Players/Bots/Pets Only):** Tune `Melee`, `Direct`, `Dot`, and `Heal` multipliers (`ClassBalancing.Class.<Class>.<Stat>`, default `1.0`) across all 10 classes via `.conf` or live in RAM (`.cb class`) on top of individual spell/talent `.ini` edits, with zero CPU overhead when left at `1.0` and zero impact on NPCs.
* **Zero Alt-Tab Live RAM Spell Editor & Profile Saving (v1.2.0):** Test edits live in-game via `.cb set <spellId> <key> <expr>`, clear unsaved experiments with `.cb resetlive`, or export them cleanly into `profiles/<name>.ini` via `.cb save [name]`.
* **Switchable Balancing Profiles (`.cb profile`):** Use the exported class/item files as a read-only **catalogue** and store your own presets inside `configs/modules/class_balancing/profiles/` (as single `.ini` files or subfolders). Switch presets live in-game with `.cb profile <name|off|list>` — your profiles are never overwritten by `.cb export force`.
* **Uncapped `ProcChance` (v1.1.0):** `ProcChance` is no longer clamped to `100%` during RAM patching, allowing you to compensate for core divisor penalties (such as *Chain Lightning*'s `/3` *Lightning Overload* scaling).
* **Automatic Client Cooldown Reset for 0s Cooldowns (v1.1.0):** When a spell's `Cooldown` or `CategoryCooldown` is reduced to `0 ms` (e.g., *Thunderstorm* `CategoryCooldown = -45000` or `*0`), the module automatically resets `SpellHistory` and sends a delayed `SMSG_CLEAR_COOLDOWN` packet to unlock the client action bar button without any MPQ patch.
* **Math-Based Live Editing (`+`, `-`, `*`, `/`):** Remove the leading `#` on any `[SpellID]` and its fields, apply relative math (e.g., `*1.25`, `-1500`, `+267`), and run `.cb reload` in-game — no server restart required.
* **RAM-Patched `SpellInfo`, `SpellProcEntry` & `SpellBonusEntry`:** Modifies BasePoints, DoT/HoT tick intervals (`Amplitude`), Cooldowns, Category Cooldowns, Mana/Resource costs, Max Stacks, Proc Chances, Procs Per Minute (`ProcsPerMinute`), Internal Cooldowns (`ProcCooldown` in ms), and Spell Power / Attack Power coefficients.
* **Player/Bot/Pet-Only Combat Hooks:** Supports `DirectDamageMod`, `DotDamageMod`, `DamageMod`, `HealMod`, `Duration` (ms), and `ExtraCasts` (up to `+20` free extra casts/hits with anti-recursion protection) — even on spells driven by hardcoded C++ scripts.
* **Live In-Game Spell Inspector (`.cb inspect <SpellID>`):** Displays live vs. original values for `SpellInfo`, `SpellProcEntry` (Chance, PPM, ICD), `spell_bonus_data` coefficients, active `PlayersOnly` hooks, and `NPC Guard` ratios.
* **Strongly Recommended Companion Addon (`ClassBalancingTooltip`):** Plug-and-play WoW 3.3.5a Lua addon that hooks `GameTooltip` and `ItemRefTooltip` to display active `[Class Balancing]` changes under Blizzard's native tooltips in any client language, updating live on `.cb reload` or `.cb profile` with no `/reload` required.

---

## 📖 Balancing Wiki & Complete Guide

<details> <summary><strong>1. Exporting & Finding Your <code>.ini</code> Files (Catalogue & Profiles Workflow)</strong></summary>

1. Start `worldserver` and log in with an Administrator account (or use the server console).

2. Run:

   ```text
   .cb export
   ```

   *(Use `.cb export force` later if you want to regenerate and overwrite the exported catalogue files with fresh templates.)*

3. Open your server runtime directory (next to `worldserver.exe` / `worldserver.conf`) and navigate to:

   ```text
   configs/modules/class_balancing/
   ```

4. Inside each class folder (e.g., `shaman/`, `warrior/`, `hunter/`), you will find:

   * **`base_spells.ini`** — Core class spells (including Death Knight Runeforging) plus recursively linked triggered spells and temporary weapon enchant passives.
   * **`<spec>_talents.ini`** — One file per talent tree (3 per class), plus `ferocity_pet_talents.ini`, `tenacity_pet_talents.ini`, and `cunning_pet_talents.ini` for Hunters.
   * **`glyphs.ini`** — Major & Minor class glyphs.
   * **`enchants_and_buffs.ini`** — Weapon imbues, Rogue poisons, Warlock stones, triggered attacks (e.g., *Windfury Attack* Main-Hand/Off-Hand, *Lightning Overload* procs), hidden buffs, and class procs.
   * **`pets_and_summons.ini`** — Abilities for pets, demons, ghouls, gargoyles, elementals, totems, spirit wolves, shadowfiends, treants, and tameable Hunter pet families.

5. Inside **`configs/modules/class_balancing/items/`** (new in **v1.1.0**), you will find:

   * **`item_sets.ini`** — Tier, dungeon, and PvP set bonuses from `ItemSet.dbc` with `(2pc)` / `(4pc)` tags.
   * **`trinkets.ini`** — Equip procs, On-Use effects, and Chance-on-Hit spells from trinkets.
   * **`weapons_and_gear_procs.ini`** — Chance-on-Hit, On-Use, and triggered Equip effects from weapons, relics/librams/idols/totems/sigils, and armor.

#### Recommended Workflow: Use Exports as a Catalogue + `profiles/`

Instead of editing the exported files directly (which could be overwritten if you ever run `.cb export force`), **keep the exported class/item files commented out as a reference catalogue** and create your own presets inside **`configs/modules/class_balancing/profiles/`**:

* Single-file profile (can mix Spell IDs from all 10 classes + items):
  * `configs/modules/class_balancing/profiles/x2.ini`
  * `configs/modules/class_balancing/profiles/fun_x20.ini`
* Multi-file folder profile:
  * `configs/modules/class_balancing/profiles/raid_tuned/shaman.ini`
  * `configs/modules/class_balancing/profiles/raid_tuned/trinkets.ini`

Files inside `profiles/` are **ignored by default** until you activate one:

* In-game (live, instant): `.cb profile x2` / `.cb profile fun_x20` / `.cb profile off` / `.cb profile list`
* Persistent on server restart: set `ClassBalancing.ActiveProfile = "x2"` in `mod_class_balancing.conf`.

> **💡 Can't find a proc or triggered spell in `base_spells.ini` or `<spec>_talents.ini`?** In WoW 3.3.5a, many proc-triggered versions of base spells (such as *Lightning Overload* repeats or *Windfury Attack*) use separate hidden Spell IDs and are exported into **`enchants_and_buffs.ini`**.
>
> **How to find the exact Spell ID of any proc:**
>
> 1. Trigger the spell in-game and open your **Combat Log**.
> 2. **Click the spell name** that dealt the proc damage/healing to open its tooltip.
> 3. Use a lightweight 3.3.5a tooltip ID addon (such as **idTip** or similar) to read the exact **Spell ID** directly on the tooltip — or look it up on **Wowhead (WotLK)** / another 3.3.5a spell database.
> 4. Search that Spell ID in `enchants_and_buffs.ini` (or add a `[SpellID]` block manually to your profile `.ini`).

</details>

<details> <summary><strong>2. Editing Syntax & Complete Reference of Supported Keys</strong></summary>

By default, **every line in the exported `.ini` files starts with `#` (disabled/commented out)** so nothing is modified until you explicitly activate it.

To activate a modification:

1. **Remove the `#` at the beginning of the `[SpellID]` line** *(mandatory — if `# [SpellID]` still has a `#`, the entire block is ignored!)*.
2. **Remove the `#` at the beginning of each key you want to change**, then set a math expression using `+`, `-`, `*`, or `/` *(you can leave the `#` description comments on the right side — they are ignored)*.
3. **Save the file** and run **`.cb reload`** (or `.reload config`) in-game. *(To revert a change later, simply put `#` back in front of the line or `[SpellID]` and run `.cb reload`.)*

#### Visual Before / After Example

**❌ Before (Inactive — everything starts with `#`):**

```ini
# [49233]
# Effect0.BasePoints = *1.0    # Direct School Damage (Base: 499)
# CategoryCooldown   = +0      # CategoryRecoveryTime in ms (Base: 6000 ms)
```

**✅ After (Active — leading `#` removed on `[49233]` and the 2 edited lines):**

```ini
[49233]
Effect0.BasePoints = *1.25   # Direct School Damage (Base: 499 -> 624)
CategoryCooldown   = -1500   # CategoryRecoveryTime in ms (Base: 6000 ms -> 4500 ms)
```

#### Supported Keys

| Key | Engine | Example | Description |
| :--- | :---: | :--- | :--- |
| `Effect0.BasePoints` / `Effect1` / `Effect2` | RAM (`SpellInfo`) | `*1.25` / `+100` | Modifies raw effect base points (Damage, Heal, Aura %, Extra Attacks, etc.). |
| `Effect0.Amplitude` / `Effect1` / `Effect2` | RAM (`SpellInfo`) | `-500` / `*0.75` | Modifies DoT/HoT/periodic tick interval in milliseconds. |
| `Cooldown` | RAM (`SpellInfo`) | `-2000` / `*0` | Modifies `RecoveryTime` in milliseconds. Setting to `0` triggers automatic client cooldown reset (`SMSG_CLEAR_COOLDOWN`). |
| `CategoryCooldown` | RAM (`SpellInfo`) | `-1500` / `*0` | Modifies `CategoryRecoveryTime` in milliseconds. Setting to `0` triggers automatic client cooldown reset (`SMSG_CLEAR_COOLDOWN`). |
| `ManaCost` | RAM (`SpellInfo`) | `*0.8` | Modifies flat resource cost (Mana/Rage/Energy/Runic Power). |
| `ManaCostPct` | RAM (`SpellInfo`) | `*0.5` | Modifies base mana percentage cost. |
| `StackAmount` | RAM (`SpellInfo`) | `+2` | Modifies maximum stack count. |
| `ProcChance` | RAM (`SpellInfo` + `SpellProc`) | `+15` / `+267` | Modifies proc chance % (**uncapped in v1.1.0**). Patches both `SpellInfo` and active combat `SpellProcEntry`. |
| `ProcsPerMinute` | RAM (`SpellProc`) | `*1.5` / `+2.0` | Modifies PPM on PPM-based procs (e.g., *Maelstrom Weapon*, *Omen of Clarity*). |
| `ProcCooldown` | RAM (`SpellProc`) | `*0` / `-1500` | Modifies Internal Cooldown (ICD) in milliseconds (use `*0` to remove ICD). |
| `SPCoeff.Direct` / `SPCoeff.Dot` | RAM (`spell_bonus_data`) or Hook | `*1.20` / `+0.15` | Modifies Spell Power direct or periodic coefficient. Falls back to Player-only hook if no DB row exists. |
| `APCoeff.Direct` / `APCoeff.Dot` | RAM (`spell_bonus_data`) or Hook | `*1.25` / `+0.10` | Modifies Attack Power direct or periodic coefficient. Falls back to Player-only hook if no DB row exists. |
| `PlayersOnly` | Flag | `true` / `false` | Routes `BasePoints` and coefficients strictly to Player/Bot/Pet hooks without touching shared `SpellInfo` in RAM. |
| `DamageMod` | Player Hook | `*1.15` | Multiplies/adjusts both Direct and DoT damage (Players/Bots/Pets only). |
| `DirectDamageMod` | Player Hook | `*1.20` / `+500` | Multiplies/adjusts direct damage (Players/Bots/Pets only; works on C++-scripted spells). |
| `DotDamageMod` | Player Hook | `*1.30` | Multiplies/adjusts periodic DoT tick damage (Players/Bots/Pets only). |
| `HealMod` | Player Hook | `*1.15` | Multiplies/adjusts direct heals and HoTs (Players/Bots/Pets only). |
| `Duration` | Player Hook | `+6000` / `*1.5` | Modifies aura/DoT/HoT/buff duration in milliseconds (Players/Bots/Pets only). |
| `ExtraCasts` | Player Hook | `+1` .. `+20` | Triggers extra free casts/hits per cast with anti-recursion guard (capped at 20, Players/Bots/Pets only). |

</details>

<details> <summary><strong>3. Multi-File & Multi-Spell Mechanics (Example: Shaman Windfury Weapon)</strong></summary>

In WoW 3.3.5a, some complex abilities are split across **multiple Spell IDs** (the cast spell, a hidden passive proc aura, and one or more triggered attack spells). Because the exporter avoids duplicating the same Spell ID across files, **you may occasionally need to edit two different `.ini` files for a single mechanic** (or place both blocks together in your own profile `.ini`).

#### Concrete Example: Shaman *Windfury Weapon*

*Windfury Weapon* uses **3 separate Spell IDs** across **2 files**:

| Component | Spell ID | File Location | What You Can Tune |
| :--- | :---: | :--- | :--- |
| **Weapon Imbue Cast (Ranks 1–8)** | `[8232]` .. `[58804]` | `shaman/base_spells.ini` | Only controls the 30-minute imbue duration (`Base: 1799` = 1800s) and mana cost. |
| **Shared Proc Passive** | **`[33757]`** | `shaman/base_spells.ini` *(directly under `[8232]` Rank 1)* | Shared across all 8 ranks! Controls **`ProcChance`** (Base: 20%) and **`ProcCooldown`** (Base ICD: 3000 ms). |
| **Main-Hand Attack** | **`[25504]`** | `shaman/enchants_and_buffs.ini` | Tagged `[Main-Hand]`. Controls Main-Hand damage (`DirectDamageMod`, `APCoeff.Direct`) and `ExtraCasts`. |
| **Off-Hand Attack** | **`[33750]`** | `shaman/enchants_and_buffs.ini` | Tagged `[Off-Hand]`. Controls Off-Hand damage (`DirectDamageMod`, `APCoeff.Direct`) and `ExtraCasts`. |

**Example: Remove Windfury's 3s ICD, boost Main-Hand damage, and add extra hits:**

```ini
[33757]
ProcChance   = +10          # 20% + 10% = 30% proc chance
ProcCooldown = *0           # Removes the 3000 ms internal cooldown (0 ms ICD)

[25504]
DirectDamageMod = +186      # Equivalent to +1000 AP on a 2.60 speed Main-Hand weapon
ExtraCasts      = +1        # 2 base hits x (1 + 1) = 4 hits per Main-Hand proc
```

Run `.cb reload` and verify with `.cb inspect 33757` and `.cb inspect 25504`.

</details>

<details> <summary><strong>4. Standard Spell Example (Flame Shock Rank 9) & Lightning Overload Notes</strong></summary>

In `shaman/base_spells.ini` (or your own profile `.ini`):

```ini
[49233]
Effect0.BasePoints = *1.25   # +25% Direct Damage (Base: 499)
Effect1.BasePoints = *1.40   # +40% DoT Damage (Base: 138)
CategoryCooldown   = -1500   # -1.5s Cooldown (Base: 6000 ms -> 4500 ms)
Duration           = +6000   # +6s DoT Duration (Players/Bots/Pets)
SPCoeff.Direct     = *1.20   # +20% Direct Spell Power Coefficient
```

#### Chain Lightning vs. Lightning Overload (`/3` Divisor & Exact Triggered Spell IDs)

* **Lightning Bolt Overload** scales directly from `[30679]` (*Lightning Overload Rank 3*, 33% base chance) in `shaman/elemental_talents.ini`, so raising `ProcChance` to `100%` yields \~100% repeats.

* **Chain Lightning Overload** has an AoE/multi-target penalty in AzerothCore's C++ script (`spell_sha_lightning_overload`) that effectively divides its proc rate by **3** compared to *Lightning Bolt*. As a result, `100%` `ProcChance` on `[30679]` still feels like \~33.3% on *Chain Lightning*.

* **Uncapped `ProcChance` workaround (v1.1.0):** Raise `ProcChance` above `100%` (e.g., `+267` on `[30679]` for `300%`) in `shaman/elemental_talents.ini` (or your profile) and test on a training dummy.

* **Tuning Overload Repeat Damage (50% -> 75% or 100%):** In AzerothCore, the C++ script for *Lightning Overload* always casts the **Rank 1** triggered Spell ID and dynamically injects 50% of your actual rank's damage. Because of this, you should edit **`DirectDamageMod`** on those two IDs inside **`shaman/enchants_and_buffs.ini`** (or your profile):

  ```ini
  [45284]
  DirectDamageMod = *1.5   # Lightning Bolt Overload (all ranks: 50% -> 75%, or *2.0 for 100%)
  
  [45297]
  DirectDamageMod = *1.5   # Chain Lightning Overload (all ranks: 50% -> 75%, or *2.0 for 100%)
  ```

</details>

---

## ✅ What IS Possible vs. ❌ What is NOT Possible (Limitations)

<details> <summary><strong>Click to view full capabilities & technical limitations of a plug-and-play 3.3.5a module</strong></summary>

### ✅ What IS Possible

* Tuning damage, DoTs, heals, HoTs, shields/absorbs, stat buffs, tick intervals, cooldowns (including automatic client unlock when set to `0s`), resource costs, max stacks, and aura durations for **all 10 classes, talents, glyphs, weapon enchants, poisons, runeforges, item sets, trinkets, gear procs, pets, totems, and summons**.
* Switching between multiple balancing presets live in-game via **`.cb profile`** without losing custom edits during `.cb export force`.
* Tuning **proc chances (`ProcChance` — uncapped in v1.1.0), PPM (`ProcsPerMinute`), and internal cooldowns (`ProcCooldown`)** for any spell backed by `SpellInfo` or AzerothCore's `spell_proc` table.
* Tuning **Spell Power and Attack Power coefficients** (both direct and DoT/HoT) even on spells that have no explicit row in `spell_bonus_data`.
* Adding **extra free casts/hits** (`ExtraCasts`) to active or triggered spells with built-in anti-recursion protection.
* Keeping **NPCs, bosses, and `mod-global-scaling` completely unaffected** via `ProtectNPCs = 1` or `PlayersOnly = true`.
* **Live hot-reloading (`.cb reload`)** and **instant 100% revert to native 3.3.5a** (`Enable = 0`) with zero database cleanup.
* **Live in-game tooltip updates** via the included Lua addon (`ClassBalancingTooltip`) without requiring any MPQ patch.

### ❌ What is NOT Possible (Technical Limitations)

* **Overriding Hardcoded C++ Core Scripts:**
  * *Chain Lightning Overload (`/3` penalty):* Uncapping `ProcChance` above `100%` can compensate for divisor-based scaling, but cannot override a separate hardcoded C++ roll if AzerothCore executes one independently.
  * *Windfury Weapon AP & 2-hit loop:* AzerothCore reads Windfury's rank AP bonus from `SpellItemEnchantment.dbc` and loops `CastCustomSpell(25504)` twice in C++. Use `DirectDamageMod` / `APCoeff.Direct` for damage and `ExtraCasts` for additional hits.
  * *Hardcoded C++ ICDs:* If a proc's ICD is enforced in C++ via `AddSpellCooldown()` rather than `spell_proc`, `ProcCooldown` shows `0 ms` in `.cb inspect` and cannot override it.
* **Taking Spells Off the Global Cooldown (Off-GCD):** The 3.3.5a client reads GCD categories (`StartRecoveryCategory` / `StartRecoveryTime`) from its local `Spell.dbc` and blocks casts locally during an active GCD without sending any packet to the server; true off-GCD spells therefore require a client MPQ patch.
* **Creating New Spells or Changing Core Mechanics:** Cannot invent brand-new spells, change targeting types (single-target to AoE), or alter spell animations/visuals.
* **Rewriting Native Blizzard Tooltip Text Without MPQ Patches:** The server cannot alter Blizzard's original DBC description text; use the **strongly recommended `ClassBalancingTooltip` addon** for the `[Class Balancing]` block below native tooltips.
* **Hidden Triggered Spell Tooltips:** The Lua addon matches by exact **Spell ID**, so hidden triggered IDs (such as `[25504]`, `[45284]`, `[45297]`) only display their block when hovered directly (e.g., Combat Log links).
* **Already-Active Buffs/Passives on Disable:** Disabling the module (`Enable = 0` + `.cb reload`) immediately reverts new casts, while already-active auras persist until re-cast or relogged.

</details>

---

## 🧩 Companion Addon & Control Panel (`ClassBalancingTooltip` v1.2.0) — Strongly Recommended

While `mod-class-balancing` is **100% plug-and-play server-side** and works even if players install nothing, **installing the included `ClassBalancingTooltip` addon (`addons/ClassBalancingTooltip/`) is strongly recommended** so players see live changes directly in tooltips and admins can tune classes and spells live in-game with zero MPQ patches:

* **Full Tooltip Coverage (Zero Client Patches, Language-Agnostic):** Hooks Spellbook, Action Bars, Macros, Chat Links (`ItemRefTooltip`), Player & Hunter Pet Talents, Glyphs, Buffs/Debuffs, and **Items/Trinkets (`OnTooltipSetItem`)**.
* **Spacious 6-Tab Control Panel (`540 × 560` — `/cb`, Draggable Minimap Book Button at `135°`):**
  * **Overview:** Live module summary, 1-click **Profile Switcher**, live admin switches (`Module`, `Protect NPCs`, `Force Players Only`, `Debug Log`), and quick actions.
  * **Classes (`/cb classes`):** Color-coded 10-class grid to adjust **Melee / Direct / DoT / Heal** global multipliers live in RAM.
  * **Spell Editor (`/cb edit`):** Live RAM spell editor with **`Use Last Cast Spell`**, 15-field picker, quick expression pills (`*0.5` to `+1`), `Apply Live in RAM`, `Mark PlayersOnly`, and **`Save to Profile`**.
  * **Inspector (`/cb inspect`):** In-window `.cb inspect` viewer with `Inspect Last Cast` and `Edit Spell`.
  * **Modified (`/cb list`):** Paginated, searchable browser of every active modified spell (hover for tooltip, `Shift+Click` to link, click to edit).
  * **Options (`/cb options`):** Independent spell/item tooltip toggles, Minimap button toggle, and native **Interface → AddOns → Class Balancing** integration.

---

## 🛠️ In-Game Commands

### Server Commands (`.cb`)

| Command | Permission | Console | Description |
| :--- | :---: | :---: | :--- |
| `.cb export [force]` | Administrator | Yes | Generates all per-class and `items/` `.ini` catalogue files in `ClassBalancing.ConfigDir`. Add `force` to overwrite existing catalogue files (never touches `profiles/`). |
| `.cb reload` | Administrator | Yes | Restores native 3.3.5a values, reloads all `.ini` files (keeping the active profile), and broadcasts updated tooltips to connected addon users. |
| `.cb toggle` | Administrator | Yes | Toggles `ClassBalancing.Enable` ON or OFF live in RAM (restoring 3.3.5a defaults immediately when disabled). |
| `.cb opt <protectnpcs\|forceplayersonly\|debuglog> [on\|off]` | Administrator | Yes | Toggles core module switches live in RAM without editing `mod_class_balancing.conf`. |
| `.cb class <class\|all> <melee\|direct\|dot\|heal\|all\|reset> [mult]` | Administrator | Yes | Sets or resets global per-class multipliers (`0.05`–`10.0`) for Players, Playerbots, and Pets live in RAM. |
| `.cb set <spellId> <key\|reset> [expr]` | Administrator | Yes | Applies or resets a live RAM spell modification (e.g., `.cb set 49238 DirectDamageMod *1.25`) with instant tooltip broadcast. |
| `.cb resetlive` | Administrator | Yes | Clears all unsaved live RAM spell overrides and reloads `.ini` files cleanly. |
| `.cb save [profileName]` | Administrator | Yes | Saves all active live RAM spell edits into `<ConfigDir>/profiles/<profileName>.ini` for reuse via `.cb profile`. |
| `.cb profile [name\|off\|list]` | Administrator | Yes | Lists available profiles in `<ConfigDir>/profiles/`, switches live to a profile (`.ini` file or folder), or disables the active profile (`off`). |
| `.cb inspect <SpellID>` | Administrator | Yes | Displays live vs. original `SpellInfo`, `SpellProc` (Chance/PPM/ICD), `spell_bonus_data` coefficients, `PlayersOnly` hooks, and `NPC Guard` ratios (and pushes to the addon Inspector). |
| `.cb sync` | Player | No | Called automatically by `ClassBalancingTooltip` on login to subscribe to live state and tooltip sync. |

### Client Addon Commands (`/cb`)

| Command | Description |
| :--- | :--- |
| `/cb` | Opens or closes the **Class Balancing Control Panel** (Overview & Profile Switcher). |
| `/cb classes` | Opens the **Classes** tab (Global 10-Class Melee/Direct/DoT/Heal multipliers). |
| `/cb edit` | Opens the **Spell Editor** tab (Live RAM tuning & Save to Profile). |
| `/cb inspect <spellId>` | Inspects a Spell ID and opens the **Inspector** tab. |
| `/cb list` | Opens the searchable **Modified Spells Browser** tab. |
| `/cb sync` | Manually requests a fresh state and tooltip sync from the server. |
| `/cb toggle` | Toggles the `[Class Balancing]` tooltip block ON or OFF locally. |
| `/cb minimap` | Toggles the draggable Minimap button ON or OFF. |

---

## ⚙️ Server Configuration (`mod_class_balancing.conf.dist`)

| Option | Default | Description |
| :--- | :---: | :--- |
| `ClassBalancing.Enable` | `1` | Master toggle (`1` = Enabled, `0` = Disabled & restores all 3.3.5a defaults on `.reload config`). |
| `ClassBalancing.ConfigDir` | `"configs/modules/class_balancing"` | Directory containing class/spec, `items/`, and `profiles/` `.ini` files. |
| `ClassBalancing.ActiveProfile` | `""` | Optional default profile name (file or folder inside `<ConfigDir>/profiles/`) loaded automatically on startup and `.reload config`. |
| `ClassBalancing.ProtectNPCs` | `1` | Automatically counter-scales RAM-patched `BasePoints` when cast by NPCs so NPCs keep exact 3.3.5a / `mod-global-scaling` values. |
| `ClassBalancing.ForcePlayersOnly` | `0` | Forces all Damage/DoT/Heal `BasePoints` edits across all `.ini` files to run strictly via Player/Playerbot/Pet hooks. |
| `ClassBalancing.DebugLog` | `0` | Logs every patched spell field to the `worldserver` console on startup/reload. |
| `ClassBalancing.Class.<Class>.{Melee\|Direct\|Dot\|Heal}` | `1.0` | Optional global multipliers per class (`Warrior`, `Paladin`, `Hunter`, `Rogue`, `Priest`, `DeathKnight`, `Shaman`, `Mage`, `Warlock`, `Druid`) for Players, Playerbots, and Pets only (zero overhead when all are `1.0`). |

---

## 🛠️ Installation & Usage

### 1. Server Module Installation

1. Clone or copy `mod-class-balancing` into your AzerothCore `modules/` directory:

   ```bash
   cd /path/to/azerothcore-wotlk/modules
   git clone https://github.com/mama128/mod-class-balancing.git mod-class-balancing
   ```

2. Re-run **CMake** and compile `worldserver`.

3. Copy `conf/mod_class_balancing.conf.dist` into your server's `configs/modules/` directory and rename it to `mod_class_balancing.conf`.

4. Start `worldserver` and run `.cb export` in-game (or from the server console) to generate all catalogue `.ini` files.

5. Either edit any `.ini` file directly, or create a custom profile in `configs/modules/class_balancing/profiles/my_profile.ini` and activate it live with `.cb profile my_profile`.

### 2. Client Addon Installation (Strongly Recommended)

1. Copy the folder `addons/ClassBalancingTooltip/` from this repository into your WoW 3.3.5a client:

   ```text
   <WoW_3.3.5a>/Interface/AddOns/ClassBalancingTooltip/
   ```

2. Launch WoW, click **AddOns** on the character selection screen, and enable **Class Balancing Tooltip**.

3. Log in and type `/cb` to verify the live sync count.

---

## Compatibility & License

- **Core:** AzerothCore WotLK 3.3.5a (build `12340`)
- **Footprint:** 100% RAM-only — zero core patches, zero SQL writes, zero client DBC/MPQ edits (instant revert to native 3.3.5a via `ClassBalancing.Enable = 0` + `.cb reload`)
- **Client Addon:** Strongly recommended `ClassBalancingTooltip` (`CHAT_MSG_ADDON`, zero MPQ patches, zero packets sent to Playerbots); 100% functional server-side without the addon
- **Compatible Modules & Playstyles:**
  - Full ecosystem synergy (zero hard C++ dependencies): [`mod-global-scaling`](https://github.com/mama128/mod-global-scaling) (automatic `ProtectNPCs = 1` counter-scaling), [`mod-global-scaling-loot`](https://github.com/mama128/mod-global-scaling-loot), [`mod-global-scaling-objectives`](https://github.com/mama128/mod-global-scaling-objectives), and [`mod-epic-bosses`](https://github.com/mama128/mod-epic-bosses)
  - `mod-playerbots` (combat hooks apply to Players, Playerbots, and Pets/Totems/Guardians), solo play, and group/raid play
- **License:** [GNU AGPL v3](https://www.gnu.org/licenses/agpl-3.0.en.html)

