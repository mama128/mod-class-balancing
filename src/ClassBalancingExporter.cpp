#include "ClassBalancing.h"
#include "CreatureData.h"
#include "DBCStores.h"
#include "ItemTemplate.h"
#include "Log.h"
#include "ObjectMgr.h"
#include "SharedDefines.h"
#include "SpellInfo.h"
#include "SpellMgr.h"
#include <algorithm>
#include <cctype>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <map>
#include <set>
#include <sstream>
#include <vector>

namespace fs = std::filesystem;

namespace
{
    constexpr uint32 SKILL_ID_RUNEFORGING = 776;
    constexpr uint8 MAX_RECURSION_DEPTH = 3;

    struct ClassMeta
    {
        uint8 classId;
        uint32 classMask;
        uint32 spellFamily;
        std::string folderName;
    };

    // Hunter is placed last so all Warlock/DK/Mage/Shaman pet families are claimed before Hunter grabs remaining tameable families
    std::vector<ClassMeta> const ClassList =
    {
        { CLASS_WARRIOR,      1 << (CLASS_WARRIOR - 1),      SPELLFAMILY_WARRIOR,     "warrior" },
        { CLASS_PALADIN,      1 << (CLASS_PALADIN - 1),      SPELLFAMILY_PALADIN,     "paladin" },
        { CLASS_ROGUE,        1 << (CLASS_ROGUE - 1),        SPELLFAMILY_ROGUE,       "rogue" },
        { CLASS_PRIEST,       1 << (CLASS_PRIEST - 1),       SPELLFAMILY_PRIEST,      "priest" },
        { CLASS_DEATH_KNIGHT, 1 << (CLASS_DEATH_KNIGHT - 1), SPELLFAMILY_DEATHKNIGHT, "death_knight" },
        { CLASS_SHAMAN,       1 << (CLASS_SHAMAN - 1),       SPELLFAMILY_SHAMAN,      "shaman" },
        { CLASS_MAGE,         1 << (CLASS_MAGE - 1),         SPELLFAMILY_MAGE,        "mage" },
        { CLASS_WARLOCK,      1 << (CLASS_WARLOCK - 1),      SPELLFAMILY_WARLOCK,     "warlock" },
        { CLASS_DRUID,        1 << (CLASS_DRUID - 1),        SPELLFAMILY_DRUID,       "druid" },
        { CLASS_HUNTER,       1 << (CLASS_HUNTER - 1),       SPELLFAMILY_HUNTER,      "hunter" }
    };

    std::string GetSpecName(uint8 classId, uint32 tabPage)
    {
        switch (classId)
        {
            case CLASS_WARRIOR:      return tabPage == 0 ? "Arms"          : (tabPage == 1 ? "Fury"         : "Protection");
            case CLASS_PALADIN:      return tabPage == 0 ? "Holy"          : (tabPage == 1 ? "Protection"   : "Retribution");
            case CLASS_HUNTER:       return tabPage == 0 ? "Beast Mastery" : (tabPage == 1 ? "Marksmanship" : "Survival");
            case CLASS_ROGUE:        return tabPage == 0 ? "Assassination" : (tabPage == 1 ? "Combat"       : "Subtlety");
            case CLASS_PRIEST:       return tabPage == 0 ? "Discipline"    : (tabPage == 1 ? "Holy"         : "Shadow");
            case CLASS_DEATH_KNIGHT: return tabPage == 0 ? "Blood"         : (tabPage == 1 ? "Frost"        : "Unholy");
            case CLASS_SHAMAN:       return tabPage == 0 ? "Elemental"     : (tabPage == 1 ? "Enhancement"  : "Restoration");
            case CLASS_MAGE:         return tabPage == 0 ? "Arcane"        : (tabPage == 1 ? "Fire"         : "Frost");
            case CLASS_WARLOCK:      return tabPage == 0 ? "Affliction"    : (tabPage == 1 ? "Demonology"   : "Destruction");
            case CLASS_DRUID:        return tabPage == 0 ? "Balance"       : (tabPage == 1 ? "Feral Combat" : "Restoration");
            default:                 return "Spec_" + std::to_string(tabPage);
        }
    }

    std::string GetPetSpecName(uint32 talentTabId)
    {
        switch (talentTabId)
        {
            case 409: return "Tenacity";
            case 410: return "Ferocity";
            case 411: return "Cunning";
            default:  return "PetSpec_" + std::to_string(talentTabId);
        }
    }

    std::string SanitizeFilename(std::string name)
    {
        std::string out;
        for (char c : name)
        {
            if (std::isalnum(static_cast<unsigned char>(c)))
                out.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(c))));
            else if (c == ' ' || c == '-' || c == '_')
                out.push_back('_');
        }
        return out.empty() ? "unknown" : out;
    }

    bool IsJunkSpellName(SpellInfo const* spell)
    {
        if (!spell || !spell->SpellName[0] || spell->SpellName[0][0] == '\0')
            return true;

        std::string name = spell->SpellName[0];
        if (name.rfind("Item -", 0) == 0 ||
            name.rfind("QA", 0) == 0 ||
            name.rfind("TEST", 0) == 0 ||
            name.rfind("Test ", 0) == 0 ||
            name.find("(OLD)") != std::string::npos ||
            name.find("Monster") != std::string::npos ||
            name.find("NYI") != std::string::npos)
            return true;

        return false;
    }

    bool HasDirectDamageEffect(SpellInfo const* spell)
    {
        if (!spell)
            return false;

        for (uint8 i = 0; i < MAX_SPELL_EFFECTS; ++i)
        {
            uint32 eff = spell->Effects[i].Effect;
            if (eff == SPELL_EFFECT_SCHOOL_DAMAGE ||
                eff == SPELL_EFFECT_WEAPON_DAMAGE ||
                eff == SPELL_EFFECT_WEAPON_PERCENT_DAMAGE ||
                eff == SPELL_EFFECT_NORMALIZED_WEAPON_DMG)
                return true;
        }
        return false;
    }

    bool HasDotEffect(SpellInfo const* spell)
    {
        if (!spell)
            return false;

        for (uint8 i = 0; i < MAX_SPELL_EFFECTS; ++i)
        {
            if (spell->Effects[i].Effect == SPELL_EFFECT_APPLY_AURA &&
                spell->Effects[i].ApplyAuraName == SPELL_AURA_PERIODIC_DAMAGE)
                return true;
        }
        return false;
    }

    bool HasHealEffect(SpellInfo const* spell)
    {
        if (!spell)
            return false;

        for (uint8 i = 0; i < MAX_SPELL_EFFECTS; ++i)
        {
            SpellEffectInfo const& eff = spell->Effects[i];
            if (eff.Effect == SPELL_EFFECT_HEAL ||
                eff.Effect == SPELL_EFFECT_HEAL_MAX_HEALTH ||
                eff.Effect == SPELL_EFFECT_HEAL_PCT ||
                (eff.Effect == SPELL_EFFECT_APPLY_AURA &&
                 eff.ApplyAuraName == SPELL_AURA_PERIODIC_HEAL))
                return true;
        }
        return false;
    }

    bool HasCombatScalingEffect(SpellInfo const* spell)
    {
        return HasDirectDamageEffect(spell) || HasDotEffect(spell) || HasHealEffect(spell);
    }

    bool HasUsefulGameplayEffect(SpellInfo const* spell)
    {
        if (!spell)
            return false;

        for (uint8 i = 0; i < MAX_SPELL_EFFECTS; ++i)
        {
            SpellEffectInfo const& eff = spell->Effects[i];
            if (!eff.IsEffect())
                continue;

            if (eff.Effect != SPELL_EFFECT_DUMMY &&
                eff.Effect != SPELL_EFFECT_SCRIPT_EFFECT &&
                eff.Effect != SPELL_EFFECT_LEARN_SPELL)
                return true;
        }
        return false;
    }

    SpellBonusEntry const* FindBonusForExport(uint32 spellId, uint32& outBonusId)
    {
        if (SpellBonusEntry const* entry = sSpellMgr->GetSpellBonusData(spellId))
        {
            outBonusId = spellId;
            return entry;
        }
        uint32 firstId = sSpellMgr->GetFirstSpellInChain(spellId);
        if (firstId && firstId != spellId)
        {
            if (SpellBonusEntry const* entry = sSpellMgr->GetSpellBonusData(firstId))
            {
                outBonusId = firstId;
                return entry;
            }
        }
        outBonusId = 0;
        return nullptr;
    }

    std::string FormatFloat(float val, int precision = 3)
    {
        std::ostringstream oss;
        oss << std::fixed << std::setprecision(precision) << val;
        return oss.str();
    }

    std::string GetEffectDescription(SpellEffectInfo const& eff)
    {
        switch (eff.Effect)
        {
            case SPELL_EFFECT_SCHOOL_DAMAGE:         return "Direct School Damage";
            case SPELL_EFFECT_HEAL:                  return "Direct Heal";
            case SPELL_EFFECT_WEAPON_DAMAGE:         return "Weapon Damage (Flat)";
            case SPELL_EFFECT_WEAPON_PERCENT_DAMAGE: return "Weapon Damage (%)";
            case SPELL_EFFECT_NORMALIZED_WEAPON_DMG: return "Normalized Weapon Damage";
            case SPELL_EFFECT_ADD_EXTRA_ATTACKS:     return "Extra Attacks (+1 actual count)";
            case SPELL_EFFECT_ENERGIZE:              return "Restore Resource (Mana/Rage/Energy)";
            case SPELL_EFFECT_ENCHANT_ITEM:          return "Permanent Weapon/Item Enchant (ID " + std::to_string(eff.MiscValue) + ")";
            case SPELL_EFFECT_ENCHANT_ITEM_TEMPORARY:return "Temporary Weapon Enchant Duration in sec (Enchant ID " + std::to_string(eff.MiscValue) + ")";
            case SPELL_EFFECT_ENCHANT_HELD_ITEM:     return "Held Item Enchant (ID " + std::to_string(eff.MiscValue) + ")";
            case SPELL_EFFECT_SUMMON:                return "Summon Creature/Totem/Guardian (Entry " + std::to_string(eff.MiscValue) + ")";
            case SPELL_EFFECT_SUMMON_PET:            return "Summon Pet (Entry " + std::to_string(eff.MiscValue) + ")";
            case SPELL_EFFECT_TRIGGER_SPELL:         return "Trigger Spell (" + std::to_string(eff.TriggerSpell) + ")";
            case SPELL_EFFECT_APPLY_AURA:
            {
                switch (eff.ApplyAuraName)
                {
                    case SPELL_AURA_PERIODIC_DAMAGE:             return "Aura: Periodic Damage (DoT)";
                    case SPELL_AURA_PERIODIC_HEAL:               return "Aura: Periodic Heal (HoT)";
                    case SPELL_AURA_MOD_DAMAGE_PERCENT_DONE:     return "Aura: Damage Done (%)";
                    case SPELL_AURA_MOD_HEALING_PCT:             return "Aura: Healing Done (%)";
                    case SPELL_AURA_MOD_STAT:                    return "Aura: Modify Stat";
                    case SPELL_AURA_MOD_PERCENT_STAT:            return "Aura: Modify Stat (%)";
                    case SPELL_AURA_MOD_SPELL_CRIT_CHANCE:       return "Aura: Spell Crit Chance (%)";
                    case SPELL_AURA_ADD_PCT_MODIFIER:            return "Aura: Spell Modifier (%)";
                    case SPELL_AURA_ADD_FLAT_MODIFIER:           return "Aura: Spell Modifier (Flat)";
                    case SPELL_AURA_PROC_TRIGGER_SPELL:          return "Aura: Proc Trigger Spell (" + std::to_string(eff.TriggerSpell) + ")";
                    case SPELL_AURA_SCHOOL_ABSORB:               return "Aura: Damage Absorb Shield";
                    case SPELL_AURA_MOD_CASTING_SPEED_NOT_STACK: return "Aura: Casting Speed (%)";
                    case SPELL_AURA_MOD_MELEE_HASTE:             return "Aura: Melee Haste (%)";
                    case SPELL_AURA_MOD_ATTACK_POWER:            return "Aura: Attack Power";
                    case SPELL_AURA_MOD_RANGED_ATTACK_POWER:     return "Aura: Ranged Attack Power";
                    case SPELL_AURA_MOD_DAMAGE_DONE:             return "Aura: Spell Power / Bonus Damage";
                    case SPELL_AURA_MOD_HEALING_DONE:            return "Aura: Bonus Healing";
                    default:
                        return "Aura (Type " + std::to_string(eff.ApplyAuraName) + ")";
                }
            }
            default:
                return "Effect (Type " + std::to_string(eff.Effect) + ")";
        }
    }

    // Collects direct triggered spells AND enchant-linked spells from a SpellInfo
    void CollectDirectChildren(SpellInfo const* spell, std::vector<std::pair<uint32, std::string>>& outChildren)
    {
        if (!spell)
            return;

        for (uint8 i = 0; i < MAX_SPELL_EFFECTS; ++i)
        {
            SpellEffectInfo const& eff = spell->Effects[i];
            if (!eff.IsEffect())
                continue;

            if (eff.TriggerSpell > 0 && eff.TriggerSpell != spell->Id)
                outChildren.emplace_back(eff.TriggerSpell, "Triggered Spell");

            if (eff.Effect == SPELL_EFFECT_ENCHANT_ITEM_TEMPORARY ||
                eff.Effect == SPELL_EFFECT_ENCHANT_ITEM ||
                eff.Effect == SPELL_EFFECT_ENCHANT_HELD_ITEM)
            {
                if (SpellItemEnchantmentEntry const* ench = sSpellItemEnchantmentStore.LookupEntry(eff.MiscValue))
                {
                    for (uint8 k = 0; k < 3; ++k)
                    {
                        if (ench->spellid[k] > 0 && ench->spellid[k] != spell->Id &&
                            (ench->type[k] == ITEM_ENCHANTMENT_TYPE_COMBAT_SPELL ||
                             ench->type[k] == ITEM_ENCHANTMENT_TYPE_EQUIP_SPELL ||
                             ench->type[k] == ITEM_ENCHANTMENT_TYPE_USE_SPELL))
                        {
                            outChildren.emplace_back(ench->spellid[k], "Weapon/Item Enchant Spell");
                        }
                    }
                }
            }
        }
    }

    void CollectSummonedCreatures(SpellInfo const* spell, std::set<uint32>& outCreatureEntries)
    {
        if (!spell)
            return;

        for (uint8 i = 0; i < MAX_SPELL_EFFECTS; ++i)
        {
            SpellEffectInfo const& eff = spell->Effects[i];
            if ((eff.Effect == SPELL_EFFECT_SUMMON || eff.Effect == SPELL_EFFECT_SUMMON_PET) && eff.MiscValue > 0)
                outCreatureEntries.insert(static_cast<uint32>(eff.MiscValue));
        }
    }

    bool HasWeaponDamageEffect(SpellInfo const* spell)
    {
        if (!spell)
            return false;

        for (uint8 i = 0; i < MAX_SPELL_EFFECTS; ++i)
        {
            uint32 eff = spell->Effects[i].Effect;
            if (eff == SPELL_EFFECT_WEAPON_DAMAGE ||
                eff == SPELL_EFFECT_WEAPON_PERCENT_DAMAGE ||
                eff == SPELL_EFFECT_NORMALIZED_WEAPON_DMG)
                return true;
        }
        return false;
    }

    std::string GetSpellContextTags(SpellInfo const* spell)
    {
        if (!spell)
            return "";

        std::vector<std::string> tags;
        bool reqMainHand = spell->HasAttribute(SPELL_ATTR3_REQUIRES_MAIN_HAND_WEAPON);
        bool reqOffHand  = spell->HasAttribute(SPELL_ATTR3_REQUIRES_OFF_HAND_WEAPON);

        if (reqMainHand && reqOffHand)
            tags.push_back("Main-Hand + Off-Hand");
        else if (reqOffHand)
            tags.push_back("Off-Hand");
        else if (reqMainHand)
            tags.push_back("Main-Hand");
        else if (HasWeaponDamageEffect(spell))
        {
            if (spell->DmgClass == SPELL_DAMAGE_CLASS_RANGED)
                tags.push_back("Ranged");
            else if (spell->DmgClass == SPELL_DAMAGE_CLASS_MELEE)
                tags.push_back("Main-Hand");
        }

        if (spell->IsPassive())
            tags.push_back("Passive");

        std::string out;
        for (size_t i = 0; i < tags.size(); ++i)
        {
            if (i > 0)
                out += ", ";
            out += tags[i];
        }
        return out;
    }

    void WriteSpellBlock(std::ofstream& out, SpellInfo const* spell, uint8 depth, std::string const& relationLabel,
        bool includePlayersOnlyHint, std::set<uint32>& writtenInFile, std::map<uint32, std::string> const* extraNotes = nullptr)
    {
        if (!spell)
            return;

        std::string name = spell->SpellName[0] ? spell->SpellName[0] : "Unknown Spell";
        std::string rank = (spell->Rank[0] && spell->Rank[0][0] != '\0') ? (" (" + std::string(spell->Rank[0]) + ")") : "";
        std::string contextTags = GetSpellContextTags(spell);
        std::string extraTag;
        if (extraNotes)
        {
            auto it = extraNotes->find(spell->Id);
            if (it != extraNotes->end())
                extraTag = it->second;
        }

        std::string noteSuffix;
        if (!contextTags.empty() && !extraTag.empty())
            noteSuffix = " [" + contextTags + " | " + extraTag + "]";
        else if (!contextTags.empty())
            noteSuffix = " [" + contextTags + "]";
        else if (!extraTag.empty())
            noteSuffix = " [" + extraTag + "]";

        if (depth > 0)
        {
            std::string indent(depth * 2, ' ');
            out << "#" << indent << "--- " << relationLabel << ": [" << spell->Id << "] " << name << rank << noteSuffix << " ---\n";
        }
        else
        {
            out << "# ==============================================================================\n";
            out << "# [" << spell->Id << "] " << name << rank << noteSuffix << "\n";
            out << "# ==============================================================================\n";
        }

        out << "# [" << spell->Id << "]\n";

        bool hasDirect = HasDirectDamageEffect(spell);
        bool hasDot    = HasDotEffect(spell);
        bool hasHeal   = HasHealEffect(spell);
        bool hasCombat = hasDirect || hasDot || hasHeal;

        if (includePlayersOnlyHint || hasCombat)
            out << "# PlayersOnly        = false   # Set true to isolate Damage/DoT/Heal/Coeffs strictly to Players/Bots/Pets\n";

        for (uint8 i = 0; i < MAX_SPELL_EFFECTS; ++i)
        {
            SpellEffectInfo const& eff = spell->Effects[i];
            if (!eff.IsEffect())
                continue;

            std::string desc = GetEffectDescription(eff);
            out << "# Effect" << int(i) << ".BasePoints = *1.0    # " << desc << " (Base: " << eff.BasePoints << ")\n";

            if (eff.Amplitude > 0)
                out << "# Effect" << int(i) << ".Amplitude  = +0      # Tick Interval in ms (Base: " << eff.Amplitude << " ms)\n";
        }

        if (spell->RecoveryTime > 0)
            out << "# Cooldown           = +0      # RecoveryTime in ms (Base: " << spell->RecoveryTime << " ms)\n";

        if (spell->CategoryRecoveryTime > 0)
            out << "# CategoryCooldown   = +0      # CategoryRecoveryTime in ms (Base: " << spell->CategoryRecoveryTime << " ms)\n";

        int32 maxDuration = spell->GetMaxDuration();
        if (maxDuration > 0)
            out << "# Duration           = +0      # Aura/DoT/HoT/Buff Duration in ms (Base: " << maxDuration << " ms, Players/Bots/Pets)\n";

        if (spell->ManaCost > 0)
            out << "# ManaCost           = *1.0    # Flat Resource Cost (Base: " << spell->ManaCost << ")\n";

        if (spell->ManaCostPercentage > 0)
            out << "# ManaCostPct        = *1.0    # Base Mana % Cost (Base: " << spell->ManaCostPercentage << "%)\n";

        SpellProcEntry const* procEntry = ClassBalancingMgr::GetSpellProcEntrySafe(spell);
        if (procEntry && procEntry->ProcsPerMinute > 0.0f)
        {
            out << "# ProcsPerMinute     = *1.0    # Procs Per Minute (Base: " << FormatFloat(procEntry->ProcsPerMinute, 2) << " PPM)\n";
        }
        else if (procEntry || (spell->ProcChance > 0 && spell->ProcChance <= 100))
        {
            float baseChance = (procEntry && procEntry->Chance > 0.0f) ? procEntry->Chance : static_cast<float>(spell->ProcChance);
            out << "# ProcChance         = +0      # Proc Chance % (Base: " << FormatFloat(baseChance, 2) << "%)\n";
        }

        if (procEntry)
        {
            int64 baseIcd = ClassBalancingMgr::GetSpellProcCooldownMs(procEntry);
            out << "# ProcCooldown       = +0      # Internal Cooldown (ICD) in ms (Base: " << baseIcd << " ms)\n";
        }

        if (spell->StackAmount > 1)
            out << "# StackAmount        = +0      # Max Stacks (Base: " << spell->StackAmount << ")\n";

        // Player/Bot/Pet-only combat modifiers (never affect NPCs, also work on C++-scripted spells like Windfury)
        if (hasDirect && hasDot)
            out << "# DamageMod          = *1.0    # Global Direct + DoT Damage Mod (Players/Bots/Pets only)\n";
        if (hasDirect)
            out << "# DirectDamageMod    = *1.0    # Direct Damage Mod (+, -, *, /) (Players/Bots/Pets only)\n";
        if (hasDot)
            out << "# DotDamageMod       = *1.0    # Periodic DoT Damage Mod (+, -, *, /) (Players/Bots/Pets only)\n";
        if (hasHeal)
            out << "# HealMod            = *1.0    # Direct Heal & HoT Mod (+, -, *, /) (Players/Bots/Pets only)\n";

        if (!spell->IsPassive())
            out << "# ExtraCasts         = +0      # Extra free triggered casts/hits per cast (Max: 20, Players/Bots/Pets)\n";

        // Export SP / AP Coefficients for combat spells or spells present in spell_bonus_data
        uint32 bonusId = 0;
        SpellBonusEntry const* bonus = FindBonusForExport(spell->Id, bonusId);
        if (bonus || hasCombat)
        {
            std::string chainNote = (bonus && bonusId != spell->Id)
                ? (", shared chain #" + std::to_string(bonusId) + " - use PlayersOnly=true for rank-only")
                : "";

            auto writeCoeff = [&](std::string const& key, std::string const& label, float val)
            {
                if (bonus && val >= 0.0f)
                    out << "# " << key << " = *1.0    # " << label << " (Base: " << FormatFloat(val, 3) << chainNote << ")\n";
                else
                    out << "# " << key << " = +0.0    # " << label << " (Base: Default WotLK / 0.000)\n";
            };

            writeCoeff("SPCoeff.Direct    ", "Spell Power Direct Coeff",    bonus ? bonus->direct_damage : -1.0f);
            writeCoeff("SPCoeff.Dot       ", "Spell Power DoT/HoT Coeff",   bonus ? bonus->dot_damage    : -1.0f);
            writeCoeff("APCoeff.Direct    ", "Attack Power Direct Coeff",   bonus ? bonus->ap_bonus      : -1.0f);
            writeCoeff("APCoeff.Dot       ", "Attack Power DoT/HoT Coeff",  bonus ? bonus->ap_dot_bonus  : -1.0f);
        }

        out << "\n";

        // Recursively write triggered and enchant-linked spells underneath (up to MAX_RECURSION_DEPTH)
        if (depth < MAX_RECURSION_DEPTH)
        {
            std::vector<std::pair<uint32, std::string>> children;
            CollectDirectChildren(spell, children);

            for (auto const& [childId, label] : children)
            {
                if (writtenInFile.insert(childId).second)
                {
                    if (SpellInfo const* childSpell = sSpellMgr->GetSpellInfo(childId))
                        WriteSpellBlock(out, childSpell, depth + 1, label, includePlayersOnlyHint, writtenInFile, extraNotes);
                }
            }
        }
    }

    bool WriteIniFile(fs::path const& filePath, std::string const& headerTitle, std::vector<SpellInfo const*> spells,
        bool includePlayersOnlyHint, bool force, std::set<uint32>& outExportedIds,
        std::map<uint32, std::string> const* extraNotes = nullptr)
    {
        if (spells.empty())
            return false;

        if (!force && fs::exists(filePath))
        {
            for (SpellInfo const* s : spells)
                outExportedIds.insert(s->Id);
            return false;
        }

        // Sort alphabetically by name, then by Spell ID (keeps ranks in order)
        std::sort(spells.begin(), spells.end(), [](SpellInfo const* a, SpellInfo const* b)
        {
            std::string nameA = a->SpellName[0] ? a->SpellName[0] : "";
            std::string nameB = b->SpellName[0] ? b->SpellName[0] : "";
            if (nameA != nameB)
                return nameA < nameB;
            return a->Id < b->Id;
        });

        std::ofstream out(filePath, std::ios::trunc);
        if (!out.is_open())
            return false;

        out << "################################################################################\n";
        out << "# " << headerTitle << "\n";
        out << "# Uncomment any [SpellID] and its fields to apply RAM-only math (+, -, *, /).\n";
        out << "# Procs: ProcChance | ProcsPerMinute | ProcCooldown (ICD in ms)\n";
        out << "# Coefficients: SPCoeff.Direct | SPCoeff.Dot | APCoeff.Direct | APCoeff.Dot\n";
        out << "# Player/Bot/Pet-only hooks (never affect NPCs):\n";
        out << "#   PlayersOnly = true | DamageMod | DirectDamageMod | DotDamageMod | HealMod\n";
        out << "#   Duration (ms) | ExtraCasts (+1..+20)\n";
        out << "# Use '.reload config' or '.cb reload' in-game to apply changes live.\n";
        out << "################################################################################\n\n";

        std::set<uint32> writtenInFile;
        for (SpellInfo const* spell : spells)
            writtenInFile.insert(spell->Id);

        for (SpellInfo const* spell : spells)
            WriteSpellBlock(out, spell, 0, "", includePlayersOnlyHint, writtenInFile, extraNotes);

        outExportedIds.insert(writtenInFile.begin(), writtenInFile.end());
        return true;
    }

    void AppendNote(std::map<uint32, std::string>& notes, uint32 spellId, std::string const& tag)
    {
        auto& existing = notes[spellId];
        if (existing.empty())
            existing = tag;
        else if (existing.find(tag) == std::string::npos)
        {
            if (existing.size() > 140)
            {
                if (existing.rfind(", ...") == std::string::npos)
                    existing += ", ...";
                return;
            }
            existing += ", " + tag;
        }
    }

    std::string GetItemTriggerLabel(uint32 trigger)
    {
        switch (trigger)
        {
            case ITEM_SPELLTRIGGER_ON_USE:        return "On Use";
            case ITEM_SPELLTRIGGER_ON_EQUIP:      return "Equip";
            case ITEM_SPELLTRIGGER_CHANCE_ON_HIT: return "Chance on Hit";
            default:                              return "Effect";
        }
    }

    bool HasTriggeredChildSpell(SpellInfo const* spell)
    {
        if (!spell)
            return false;

        for (uint8 i = 0; i < MAX_SPELL_EFFECTS; ++i)
        {
            if (spell->Effects[i].IsEffect() && spell->Effects[i].TriggerSpell > 0)
                return true;
        }
        return false;
    }
}

uint32 ClassBalancingMgr::ExportAllConfigs(bool force)
{
    uint32 filesCreated = 0;
    fs::path root(_configDir);
    fs::create_directories(root);

    // 1. Collect all talent spells (player + hunter pet talents)
    std::set<uint32> allTalentSpells;
    std::map<uint32, std::vector<SpellInfo const*>> spellsByTalentTab;

    for (uint32 i = 0; i < sTalentStore.GetNumRows(); ++i)
    {
        TalentEntry const* talent = sTalentStore.LookupEntry(i);
        if (!talent)
            continue;

        for (uint8 r = 0; r < MAX_TALENT_RANK; ++r)
        {
            uint32 spellId = talent->RankID[r];
            if (!spellId)
                continue;

            allTalentSpells.insert(spellId);
            if (SpellInfo const* spell = sSpellMgr->GetSpellInfo(spellId))
                spellsByTalentTab[talent->TalentTab].push_back(spell);
        }
    }

    // 2. Pre-index all SpellItemEnchantment spells grouped by SpellFamilyName
    std::map<uint32, std::set<uint32>> enchantSpellsByFamily;
    for (uint32 i = 0; i < sSpellItemEnchantmentStore.GetNumRows(); ++i)
    {
        SpellItemEnchantmentEntry const* ench = sSpellItemEnchantmentStore.LookupEntry(i);
        if (!ench)
            continue;

        for (uint8 k = 0; k < 3; ++k)
        {
            if (ench->spellid[k] == 0)
                continue;

            if (ench->type[k] != ITEM_ENCHANTMENT_TYPE_COMBAT_SPELL &&
                ench->type[k] != ITEM_ENCHANTMENT_TYPE_EQUIP_SPELL &&
                ench->type[k] != ITEM_ENCHANTMENT_TYPE_USE_SPELL)
                continue;

            if (SpellInfo const* s = sSpellMgr->GetSpellInfo(ench->spellid[k]))
            {
                if (s->SpellFamilyName != SPELLFAMILY_GENERIC)
                    enchantSpellsByFamily[s->SpellFamilyName].insert(s->Id);
            }
        }
    }

    // Track creature families already claimed by non-Hunter classes (Warlock demons, DK ghoul, etc.)
    std::set<uint32> claimedPetFamilies;

    // 3. Process each class
    for (ClassMeta const& cls : ClassList)
    {
        fs::path classDir = root / cls.folderName;
        fs::create_directories(classDir);

        std::set<uint32> alreadyExported;
        std::set<uint32> summonedCreatures;
        std::set<uint32> allClassCoreSpells;

        // --- A. Base Class Spells (including Runeforging for Death Knight) ---
        std::set<uint32> baseSpellIds;
        std::vector<SpellInfo const*> baseSpells;

        for (uint32 i = 0; i < sSkillLineAbilityStore.GetNumRows(); ++i)
        {
            SkillLineAbilityEntry const* ability = sSkillLineAbilityStore.LookupEntry(i);
            if (!ability)
                continue;

            bool isDkRuneforge = (cls.classId == CLASS_DEATH_KNIGHT && ability->SkillLine == SKILL_ID_RUNEFORGING);
            if (!isDkRuneforge && (ability->ClassMask & cls.classMask) == 0)
                continue;

            if (allTalentSpells.count(ability->Spell))
                continue;

            if (!isDkRuneforge)
            {
                SkillLineEntry const* skill = sSkillLineStore.LookupEntry(ability->SkillLine);
                if (!skill || skill->categoryId != SKILL_CATEGORY_CLASS)
                    continue;
            }

            if (baseSpellIds.insert(ability->Spell).second)
            {
                if (SpellInfo const* spell = sSpellMgr->GetSpellInfo(ability->Spell))
                {
                    baseSpells.push_back(spell);
                    allClassCoreSpells.insert(spell->Id);
                    CollectSummonedCreatures(spell, summonedCreatures);
                }
            }
        }

        if (WriteIniFile(classDir / "base_spells.ini", cls.folderName + " - Base Spells", baseSpells, true, force, alreadyExported))
            ++filesCreated;

        // --- B. Talent Trees (1 file per spec) ---
        for (uint32 i = 0; i < sTalentTabStore.GetNumRows(); ++i)
        {
            TalentTabEntry const* tab = sTalentTabStore.LookupEntry(i);
            if (!tab || (tab->ClassMask & cls.classMask) == 0)
                continue;

            std::string tabName = GetSpecName(cls.classId, tab->tabpage);
            std::string fileName = SanitizeFilename(tabName) + "_talents.ini";

            auto const& tabSpells = spellsByTalentTab[tab->TalentTabID];
            for (SpellInfo const* spell : tabSpells)
            {
                allClassCoreSpells.insert(spell->Id);
                CollectSummonedCreatures(spell, summonedCreatures);
            }

            if (WriteIniFile(classDir / fileName, cls.folderName + " - " + tabName + " Talents", tabSpells, false, force, alreadyExported))
                ++filesCreated;
        }

        // --- C. Glyphs ---
        std::set<uint32> glyphSpellIds;
        std::vector<SpellInfo const*> glyphSpells;

        for (uint32 i = 0; i < sGlyphPropertiesStore.GetNumRows(); ++i)
        {
            GlyphPropertiesEntry const* glyph = sGlyphPropertiesStore.LookupEntry(i);
            if (!glyph || !glyph->SpellId)
                continue;

            SpellInfo const* spell = sSpellMgr->GetSpellInfo(glyph->SpellId);
            if (!spell || spell->SpellFamilyName != cls.spellFamily)
                continue;

            if (glyphSpellIds.insert(spell->Id).second)
            {
                glyphSpells.push_back(spell);
                allClassCoreSpells.insert(spell->Id);
                CollectSummonedCreatures(spell, summonedCreatures);
            }
        }

        if (WriteIniFile(classDir / "glyphs.ini", cls.folderName + " - Glyphs", glyphSpells, false, force, alreadyExported))
            ++filesCreated;

        // --- D. Enchants, Poisons, Runeforges, Hidden Buffs & Procs ---
        std::set<uint32> extraSpellIds;
        std::map<uint32, std::string> extraNotes;

        // 1) Enchantment-linked spells matching this class's SpellFamily (Poisons, Imbues, Runeforges, Stones)
        for (uint32 enchSpellId : enchantSpellsByFamily[cls.spellFamily])
        {
            if (!alreadyExported.count(enchSpellId))
            {
                extraSpellIds.insert(enchSpellId);
                AppendNote(extraNotes, enchSpellId, "Enchant/Imbue");
            }
        }

        // 2) Class buffs, procs, triggered attacks (Windfury Attack, Maelstrom Weapon, Clearcasting, Flurry, etc.)
        uint32 maxSpellId = sSpellMgr->GetSpellInfoStoreSize();
        for (uint32 sid = 1; sid < maxSpellId; ++sid)
        {
            if (alreadyExported.count(sid) || allClassCoreSpells.count(sid))
                continue;

            SpellInfo const* spell = sSpellMgr->GetSpellInfo(sid);
            if (!spell || spell->SpellFamilyName != cls.spellFamily)
                continue;

            if (IsJunkSpellName(spell))
                continue;

            bool hasProcEntry = (ClassBalancingMgr::GetSpellProcEntrySafe(spell) != nullptr);
            bool hasFamilyFlags = (spell->SpellFamilyFlags[0] != 0 || spell->SpellFamilyFlags[1] != 0 || spell->SpellFamilyFlags[2] != 0);

            if (hasProcEntry)
            {
                extraSpellIds.insert(sid);
                AppendNote(extraNotes, sid, "Class Proc");
                CollectSummonedCreatures(spell, summonedCreatures);
            }
            else if (hasFamilyFlags && HasUsefulGameplayEffect(spell))
            {
                extraSpellIds.insert(sid);
                AppendNote(extraNotes, sid, "Class Buff/Effect");
                CollectSummonedCreatures(spell, summonedCreatures);
            }
        }

        std::vector<SpellInfo const*> extraSpells;
        extraSpells.reserve(extraSpellIds.size());
        for (uint32 sid : extraSpellIds)
        {
            if (SpellInfo const* spell = sSpellMgr->GetSpellInfo(sid))
                extraSpells.push_back(spell);
        }

        if (WriteIniFile(classDir / "enchants_and_buffs.ini", cls.folderName + " - Enchants, Buffs & Procs",
            extraSpells, true, force, alreadyExported, &extraNotes))
            ++filesCreated;

        // --- E. Pets, Demons, Totems, Guardians & Summons ---
        std::set<uint32> petSpellIds;
        std::map<uint32, std::string> petNotes;

        for (uint32 coreId : allClassCoreSpells)
        {
            if (SpellInfo const* coreSpell = sSpellMgr->GetSpellInfo(coreId))
            {
                std::vector<std::pair<uint32, std::string>> children;
                CollectDirectChildren(coreSpell, children);
                for (auto const& [cid, lbl] : children)
                {
                    if (SpellInfo const* childSpell = sSpellMgr->GetSpellInfo(cid))
                        CollectSummonedCreatures(childSpell, summonedCreatures);
                }
            }
        }

        for (uint32 entry : summonedCreatures)
        {
            CreatureTemplate const* cInfo = sObjectMgr->GetCreatureTemplate(entry);
            if (!cInfo)
                continue;

            std::string creatureTag = "Summon: " + cInfo->Name;

            for (uint32 sid : cInfo->spells)
            {
                if (sid > 0 && !alreadyExported.count(sid))
                {
                    petSpellIds.insert(sid);
                    AppendNote(petNotes, sid, creatureTag);
                }
            }

            if (PetDefaultSpellsEntry const* defPos = sSpellMgr->GetPetDefaultSpellsEntry(static_cast<int32>(cInfo->Entry)))
            {
                for (uint32 sid : defPos->spellid)
                {
                    if (sid > 0 && !alreadyExported.count(sid))
                    {
                        petSpellIds.insert(sid);
                        AppendNote(petNotes, sid, creatureTag);
                    }
                }
            }

            if (PetDefaultSpellsEntry const* defNeg = sSpellMgr->GetPetDefaultSpellsEntry(-static_cast<int32>(cInfo->Entry)))
            {
                for (uint32 sid : defNeg->spellid)
                {
                    if (sid > 0 && !alreadyExported.count(sid))
                    {
                        petSpellIds.insert(sid);
                        AppendNote(petNotes, sid, creatureTag);
                    }
                }
            }

            if (cInfo->family > 0)
            {
                claimedPetFamilies.insert(cInfo->family);
                if (PetLevelupSpellSet const* lvlSpells = sSpellMgr->GetPetLevelupSpellList(cInfo->family))
                {
                    for (auto const& [lvl, sid] : *lvlSpells)
                    {
                        if (sid > 0 && !alreadyExported.count(sid))
                        {
                            petSpellIds.insert(sid);
                            AppendNote(petNotes, sid, creatureTag);
                        }
                    }
                }
            }
        }

        // Hunter: all remaining tameable pet families + all 3 Pet Talent trees (Ferocity, Tenacity, Cunning)
        if (cls.classId == CLASS_HUNTER)
        {
            for (uint32 famId = 1; famId < sCreatureFamilyStore.GetNumRows(); ++famId)
            {
                if (claimedPetFamilies.count(famId))
                    continue;

                if (!sCreatureFamilyStore.LookupEntry(famId))
                    continue;

                if (PetLevelupSpellSet const* lvlSpells = sSpellMgr->GetPetLevelupSpellList(famId))
                {
                    std::string famTag = "Hunter Pet Family #" + std::to_string(famId);
                    for (auto const& [lvl, sid] : *lvlSpells)
                    {
                        if (sid > 0 && !alreadyExported.count(sid))
                        {
                            petSpellIds.insert(sid);
                            AppendNote(petNotes, sid, famTag);
                        }
                    }
                }
            }

            for (uint32 i = 0; i < sTalentTabStore.GetNumRows(); ++i)
            {
                TalentTabEntry const* tab = sTalentTabStore.LookupEntry(i);
                if (!tab || tab->ClassMask != 0)
                    continue;

                std::string petSpecName = GetPetSpecName(tab->TalentTabID);
                std::string fileName = SanitizeFilename(petSpecName) + "_pet_talents.ini";

                if (WriteIniFile(classDir / fileName, "hunter - " + petSpecName + " Pet Talents",
                    spellsByTalentTab[tab->TalentTabID], false, force, alreadyExported))
                    ++filesCreated;
            }
        }

        std::vector<SpellInfo const*> petSpells;
        petSpells.reserve(petSpellIds.size());
        for (uint32 sid : petSpellIds)
        {
            if (SpellInfo const* spell = sSpellMgr->GetSpellInfo(sid))
                petSpells.push_back(spell);
        }

        if (WriteIniFile(classDir / "pets_and_summons.ini", cls.folderName + " - Pets, Totems & Summons",
            petSpells, true, force, alreadyExported, &petNotes))
            ++filesCreated;
    }

    // 4. Export Item Sets, Trinkets & Weapon/Gear Procs into items/
    {
        fs::path itemsDir = root / "items";
        fs::create_directories(itemsDir);

        std::set<uint32> exportedItemSpells;

        // --- A. Item Set Bonuses (ItemSet.dbc) ---
        std::set<uint32> setSpellIds;
        std::map<uint32, std::string> setNotes;

        for (uint32 i = 0; i < sItemSetStore.GetNumRows(); ++i)
        {
            ItemSetEntry const* itemSet = sItemSetStore.LookupEntry(i);
            if (!itemSet)
                continue;

            std::string setName = (itemSet->name[0] && itemSet->name[0][0] != '\0') ? itemSet->name[0] : ("ItemSet #" + std::to_string(i));

            for (uint8 k = 0; k < MAX_ITEM_SET_SPELLS; ++k)
            {
                uint32 sid = itemSet->spells[k];
                if (!sid)
                    continue;

                if (sSpellMgr->GetSpellInfo(sid))
                {
                    setSpellIds.insert(sid);
                    std::string tag = "Set: " + setName + " (" + std::to_string(itemSet->items_to_triggerspell[k]) + "pc)";
                    AppendNote(setNotes, sid, tag);
                }
            }
        }

        std::vector<SpellInfo const*> setSpells;
        setSpells.reserve(setSpellIds.size());
        for (uint32 sid : setSpellIds)
        {
            if (SpellInfo const* spell = sSpellMgr->GetSpellInfo(sid))
                setSpells.push_back(spell);
        }

        if (WriteIniFile(itemsDir / "item_sets.ini", "Items - Set Bonuses (Tier, Dungeon & PvP Sets)",
            setSpells, true, force, exportedItemSpells, &setNotes))
            ++filesCreated;

        // --- B. Trinkets & Weapon/Armor Procs (item_template in RAM) ---
        std::set<uint32> trinketSpellIds;
        std::map<uint32, std::string> trinketNotes;

        std::set<uint32> gearProcSpellIds;
        std::map<uint32, std::string> gearProcNotes;

        if (ItemTemplateContainer const* its = sObjectMgr->GetItemTemplateStore())
        {
            for (auto const& [itemId, proto] : *its)
            {
                if (proto.Quality < ITEM_QUALITY_UNCOMMON)
                    continue;

                bool isTrinket = (proto.InventoryType == INVTYPE_TRINKET);
                bool isGear = (proto.Class == ITEM_CLASS_WEAPON || proto.Class == ITEM_CLASS_ARMOR);
                if (!isTrinket && !isGear)
                    continue;

                for (uint8 k = 0; k < MAX_ITEM_PROTO_SPELLS; ++k)
                {
                    int32 rawSid = proto.Spells[k].SpellId;
                    if (rawSid <= 0)
                        continue;

                    uint32 trigger = proto.Spells[k].SpellTrigger;
                    if (trigger != ITEM_SPELLTRIGGER_ON_USE &&
                        trigger != ITEM_SPELLTRIGGER_ON_EQUIP &&
                        trigger != ITEM_SPELLTRIGGER_CHANCE_ON_HIT)
                        continue;

                    uint32 sid = static_cast<uint32>(rawSid);
                    SpellInfo const* spell = sSpellMgr->GetSpellInfo(sid);
                    if (!spell)
                        continue;

                    bool hasProc = (ClassBalancingMgr::GetSpellProcEntrySafe(spell) != nullptr);
                    std::string tag = (isTrinket ? "Trinket: " : "Item: ") + proto.Name1 + " (" + GetItemTriggerLabel(trigger) + ")";

                    if (isTrinket)
                    {
                        if (hasProc || HasUsefulGameplayEffect(spell) || HasTriggeredChildSpell(spell))
                        {
                            trinketSpellIds.insert(sid);
                            AppendNote(trinketNotes, sid, tag);
                        }
                    }
                    else
                    {
                        // Non-trinket gear: keep Chance on Hit, On Use, and Equip spells that actually proc or trigger another spell
                        bool includeGearSpell =
                            (trigger == ITEM_SPELLTRIGGER_CHANCE_ON_HIT) ||
                            (trigger == ITEM_SPELLTRIGGER_ON_USE && (hasProc || HasUsefulGameplayEffect(spell))) ||
                            (trigger == ITEM_SPELLTRIGGER_ON_EQUIP && (hasProc || HasTriggeredChildSpell(spell)));

                        if (includeGearSpell)
                        {
                            gearProcSpellIds.insert(sid);
                            AppendNote(gearProcNotes, sid, tag);
                        }
                    }
                }
            }
        }

        std::vector<SpellInfo const*> trinketSpells;
        trinketSpells.reserve(trinketSpellIds.size());
        for (uint32 sid : trinketSpellIds)
        {
            if (!exportedItemSpells.count(sid))
                if (SpellInfo const* spell = sSpellMgr->GetSpellInfo(sid))
                    trinketSpells.push_back(spell);
        }

        if (WriteIniFile(itemsDir / "trinkets.ini", "Items - Trinkets (Equip Procs & On-Use Effects)",
            trinketSpells, true, force, exportedItemSpells, &trinketNotes))
            ++filesCreated;

        std::vector<SpellInfo const*> gearProcSpells;
        gearProcSpells.reserve(gearProcSpellIds.size());
        for (uint32 sid : gearProcSpellIds)
        {
            if (!exportedItemSpells.count(sid))
                if (SpellInfo const* spell = sSpellMgr->GetSpellInfo(sid))
                    gearProcSpells.push_back(spell);
        }

        if (WriteIniFile(itemsDir / "weapons_and_gear_procs.ini", "Items - Weapons, Relics & Gear Procs / On-Use",
            gearProcSpells, true, force, exportedItemSpells, &gearProcNotes))
            ++filesCreated;
    }

    // 5. Ensure the empty profiles/ directory exists for user-created balancing profiles
    fs::create_directories(root / "profiles");

    LOG_INFO("module", ">> [ClassBalancing] Exported {} .ini files into '{}'.", filesCreated, fs::absolute(root).string());
    return filesCreated;
}
