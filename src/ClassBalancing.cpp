#include "ClassBalancing.h"
#include "Config.h"
#include "EventProcessor.h"
#include "Log.h"
#include "ObjectAccessor.h"
#include "Opcodes.h"
#include "Player.h"
#include "ScriptMgr.h"
#include "Spell.h"
#include "SpellAuras.h"
#include "SpellHistory.h"
#include "SpellMgr.h"
#include "Unit.h"
#include "WorldPacket.h"
#include "WorldSession.h"
#include <algorithm>
#include <cctype>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <mutex>
#include <sstream>
#include <type_traits>

namespace fs = std::filesystem;

namespace
{
    constexpr char const* ADDON_PREFIX = "MCB";
    constexpr size_t ADDON_MAX_PAYLOAD = 210;
    constexpr uint32 MAX_EXTRA_CASTS = 20;

    thread_local uint32 s_extraCastDepth = 0;

    struct ExtraCastGuard
    {
        uint32& depth;
        explicit ExtraCastGuard(uint32& d) : depth(d) { ++depth; }
        ~ExtraCastGuard() { --depth; }
    };

    struct ClassConfigMeta
    {
        uint8 classId;
        char const* confKey;
        char const* alias;
        char const* label;
    };

    static const ClassConfigMeta kClassMetas[] = {
        { CLASS_WARRIOR,      "Warrior",     "war",    "Warrior"      },
        { CLASS_PALADIN,      "Paladin",     "pal",    "Paladin"      },
        { CLASS_HUNTER,       "Hunter",      "hunt",   "Hunter"       },
        { CLASS_ROGUE,        "Rogue",       "rog",    "Rogue"        },
        { CLASS_PRIEST,       "Priest",      "pri",    "Priest"       },
        { CLASS_DEATH_KNIGHT, "DeathKnight", "dk",     "Death Knight" },
        { CLASS_SHAMAN,       "Shaman",      "sham",   "Shaman"       },
        { CLASS_MAGE,         "Mage",        "mag",    "Mage"         },
        { CLASS_WARLOCK,      "Warlock",     "lock",   "Warlock"      },
        { CLASS_DRUID,        "Druid",       "dru",    "Druid"        },
    };

    template <typename T, typename = void>
    struct HasSessionIsHeadless : std::false_type {};
    template <typename T>
    struct HasSessionIsHeadless<T, std::void_t<decltype(std::declval<T*>()->IsHeadless())>> : std::true_type {};

    template <typename T, typename = void>
    struct HasSessionIsBot : std::false_type {};
    template <typename T>
    struct HasSessionIsBot<T, std::void_t<decltype(std::declval<T*>()->IsBot())>> : std::true_type {};

    template <typename SessionT>
    bool IsBotSessionSafe(SessionT* session)
    {
        if constexpr (HasSessionIsHeadless<SessionT>::value)
            if (session->IsHeadless())
                return true;
        if constexpr (HasSessionIsBot<SessionT>::value)
            if (session->IsBot())
                return true;
        return false;
    }

    bool IsLikelyBotPlayer(Player const* player)
    {
        if (!player)
            return true;
        WorldSession* session = const_cast<WorldSession*>(player->GetSession());
        if (!session)
            return true;
        if (IsBotSessionSafe(session))
            return true;
        std::string const& addr = session->GetRemoteAddress();
        if (addr.empty() || addr == "0.0.0.0" || addr == "<none>" || addr == "none" || addr == "<bot>" || addr == "Bot")
            return true;
        return false;
    }

    class ClearClientCooldownEvent : public BasicEvent
    {
    public:
        ClearClientCooldownEvent(ObjectGuid playerGuid, uint32 spellId)
            : _playerGuid(playerGuid), _spellId(spellId) { }

        bool Execute(uint64 /*e_time*/, uint32 /*p_time*/) override
        {
            Player* player = ObjectAccessor::FindPlayer(_playerGuid);
            if (!player || !player->IsInWorld() || !player->GetSession())
                return true;

            player->GetSpellHistory()->ResetCooldown(_spellId, true);

            WorldPacket data(SMSG_CLEAR_COOLDOWN, 4 + 8);
            data << uint32(_spellId);
            data << player->GetGUID();
            player->SendDirectMessage(&data);
            return true;
        }

    private:
        ObjectGuid _playerGuid;
        uint32 _spellId;
    };

    template <typename Mgr>
    auto GetProcEntryCompat(Mgr const* mgr, SpellInfo const* spellInfo, int)
        -> decltype(mgr->GetSpellProcEntry(spellInfo->Id))
    {
        return mgr->GetSpellProcEntry(spellInfo->Id);
    }

    template <typename Mgr>
    auto GetProcEntryCompat(Mgr const* mgr, SpellInfo const* spellInfo, long)
        -> decltype(mgr->GetSpellProcEntry(spellInfo))
    {
        return mgr->GetSpellProcEntry(spellInfo);
    }

    template <typename T>
    int64 ExtractProcCooldownMs(T const& cd)
    {
        if constexpr (std::is_integral_v<T>)
            return static_cast<int64>(cd);
        else
            return static_cast<int64>(cd.count());
    }

    template <typename T>
    void AssignProcCooldownMs(T& cd, int64 ms)
    {
        if constexpr (std::is_integral_v<T>)
            cd = static_cast<T>(ms);
        else
            cd = T(ms);
    }

    std::string Trim(std::string const& str)
    {
        size_t first = str.find_first_not_of(" \t\r\n");
        if (first == std::string::npos)
            return "";
        size_t last = str.find_last_not_of(" \t\r\n");
        return str.substr(first, (last - first + 1));
    }

    std::string StripComment(std::string const& line)
    {
        size_t pos = line.find_first_of("#;");
        if (pos != std::string::npos)
            return Trim(line.substr(0, pos));
        return Trim(line);
    }

    std::string ToLower(std::string str)
    {
        std::transform(str.begin(), str.end(), str.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        return str;
    }

    bool IsPlayerOrPlayerOwned(Unit* unit)
    {
        if (!unit)
            return false;
        return unit->GetCharmerOrOwnerPlayerOrPlayerItself() != nullptr;
    }

    uint8 GetOwningPlayerClass(Unit* unit)
    {
        if (!unit)
            return 0;
        if (Player* owner = unit->GetCharmerOrOwnerPlayerOrPlayerItself())
            return owner->getClass();
        return 0;
    }

    bool IsDirectDamageEffect(SpellEffectInfo const& eff)
    {
        return eff.Effect == SPELL_EFFECT_SCHOOL_DAMAGE ||
               eff.Effect == SPELL_EFFECT_WEAPON_DAMAGE ||
               eff.Effect == SPELL_EFFECT_WEAPON_PERCENT_DAMAGE ||
               eff.Effect == SPELL_EFFECT_NORMALIZED_WEAPON_DMG;
    }

    bool IsDotEffect(SpellEffectInfo const& eff)
    {
        return eff.Effect == SPELL_EFFECT_APPLY_AURA &&
               eff.ApplyAuraName == SPELL_AURA_PERIODIC_DAMAGE;
    }

    bool IsHealEffect(SpellEffectInfo const& eff)
    {
        return eff.Effect == SPELL_EFFECT_HEAL ||
               eff.Effect == SPELL_EFFECT_HEAL_MAX_HEALTH ||
               eff.Effect == SPELL_EFFECT_HEAL_PCT ||
               (eff.Effect == SPELL_EFFECT_APPLY_AURA &&
                eff.ApplyAuraName == SPELL_AURA_PERIODIC_HEAL);
    }

    bool HasDirectHealEffect(SpellInfo const* spellInfo)
    {
        if (!spellInfo) return false;
        for (uint8 i = 0; i < MAX_SPELL_EFFECTS; ++i)
            if (spellInfo->Effects[i].Effect == SPELL_EFFECT_HEAL ||
                spellInfo->Effects[i].Effect == SPELL_EFFECT_HEAL_MAX_HEALTH ||
                spellInfo->Effects[i].Effect == SPELL_EFFECT_HEAL_PCT)
                return true;
        return false;
    }

    bool HasHotEffect(SpellInfo const* spellInfo)
    {
        if (!spellInfo) return false;
        for (uint8 i = 0; i < MAX_SPELL_EFFECTS; ++i)
            if (spellInfo->Effects[i].Effect == SPELL_EFFECT_APPLY_AURA &&
                spellInfo->Effects[i].ApplyAuraName == SPELL_AURA_PERIODIC_HEAL)
                return true;
        return false;
    }

    int8 GetBasePointsEffectIndex(std::string const& key)
    {
        if (key == "Effect0.BasePoints") return 0;
        if (key == "Effect1.BasePoints") return 1;
        if (key == "Effect2.BasePoints") return 2;
        return -1;
    }

    bool IsCoefficientKey(std::string const& key)
    {
        return key == "SPCoeff.Direct" ||
               key == "SPCoeff.Dot" ||
               key == "APCoeff.Direct" ||
               key == "APCoeff.Dot";
    }

    SpellBonusEntry const* ResolveSpellBonusEntry(uint32 spellId, uint32& outBonusId)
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

    double EstimateDefaultSpCoeff(SpellInfo const* spellInfo, bool isDot)
    {
        if (!spellInfo) return 0.0;
        if (isDot)
        {
            int32 duration = spellInfo->GetMaxDuration();
            if (duration <= 0) return 0.0;
            uint32 amplitude = 0;
            for (uint8 i = 0; i < MAX_SPELL_EFFECTS; ++i)
            {
                if (IsDotEffect(spellInfo->Effects[i]) ||
                    (spellInfo->Effects[i].Effect == SPELL_EFFECT_APPLY_AURA &&
                     spellInfo->Effects[i].ApplyAuraName == SPELL_AURA_PERIODIC_HEAL))
                {
                    amplitude = spellInfo->Effects[i].Amplitude;
                    break;
                }
            }
            if (amplitude == 0) return 0.0;
            double ticks = std::max(1.0, static_cast<double>(duration) / static_cast<double>(amplitude));
            double clampedDur = std::clamp(static_cast<double>(duration), 3000.0, 15000.0);
            double totalCoeff = clampedDur / 15000.0;
            if (HasHotEffect(spellInfo)) totalCoeff *= 1.88;
            return totalCoeff / ticks;
        }
        int32 castTime = spellInfo->CastTimeEntry ? spellInfo->CastTimeEntry->CastTime : 0;
        double clampedCast = std::clamp(static_cast<double>(castTime), 1500.0, 3500.0);
        double coeff = clampedCast / 3500.0;
        if (HasDirectHealEffect(spellInfo)) coeff *= 1.88;
        return coeff;
    }

    std::string FormatMathOps(std::vector<MathOp> const& ops)
    {
        std::ostringstream oss;
        for (size_t i = 0; i < ops.size(); ++i)
        {
            if (i > 0) oss << ", ";
            oss << ops[i].op << ops[i].operand;
        }
        return oss.str();
    }

    std::string FormatSeconds(int64 ms)
    {
        std::ostringstream oss;
        oss << std::fixed << std::setprecision(ms % 1000 == 0 ? 0 : 2) << (static_cast<double>(ms) / 1000.0) << "s";
        return oss.str();
    }

    std::string FormatFloatVal(double val, int precision, bool showPlus = false)
    {
        std::ostringstream oss;
        if (showPlus) oss << std::showpos;
        oss << std::fixed << std::setprecision(precision) << val;
        return oss.str();
    }

    std::string GetShortEffectLabel(SpellEffectInfo const& eff, uint8 index)
    {
        switch (eff.Effect)
        {
            case SPELL_EFFECT_SCHOOL_DAMAGE:         return "Direct Damage";
            case SPELL_EFFECT_HEAL:                  return "Direct Heal";
            case SPELL_EFFECT_WEAPON_DAMAGE:         return "Weapon Damage";
            case SPELL_EFFECT_WEAPON_PERCENT_DAMAGE: return "Weapon Damage %";
            case SPELL_EFFECT_NORMALIZED_WEAPON_DMG: return "Weapon Damage";
            case SPELL_EFFECT_ADD_EXTRA_ATTACKS:     return "Extra Attacks";
            case SPELL_EFFECT_ENERGIZE:              return "Resource Gain";
            case SPELL_EFFECT_APPLY_AURA:
                if (eff.ApplyAuraName == SPELL_AURA_PERIODIC_DAMAGE) return "DoT Base";
                if (eff.ApplyAuraName == SPELL_AURA_PERIODIC_HEAL)   return "HoT Base";
                if (eff.ApplyAuraName == SPELL_AURA_SCHOOL_ABSORB)   return "Absorb Base";
                break;
            default: break;
        }
        return "Effect " + std::to_string(index + 1);
    }

    template <typename T>
    std::string FormatFieldLine(std::string const& label, T origVal, T curVal, std::string const& unitSuffix = "")
    {
        std::ostringstream oss;
        oss << "  " << label << ": " << curVal << unitSuffix;
        if (origVal != curVal) oss << " (Original: " << origVal << unitSuffix << ") [MODIFIED]";
        return oss.str();
    }

    std::string FormatCoeffLine(std::string const& label, float origVal, float curVal)
    {
        std::ostringstream oss;
        oss << std::fixed << std::setprecision(3) << "  " << label << ": ";
        if (curVal < 0.0f) oss << "Default WotLK (-1)";
        else oss << curVal;
        if (std::fabs(origVal - curVal) > 0.0001f) oss << " (Original: " << origVal << ") [MODIFIED]";
        return oss.str();
    }

    std::string NormalizeLiveKey(std::string const& rawKey)
    {
        std::string low = ToLower(Trim(rawKey));
        if (low == "directdamagemod" || low == "direct")     return "DirectDamageMod";
        if (low == "dotdamagemod" || low == "dot")           return "DotDamageMod";
        if (low == "damagemod" || low == "dmg" || low == "damage") return "DamageMod";
        if (low == "healmod" || low == "heal")               return "HealMod";
        if (low == "cooldown" || low == "cd")                return "Cooldown";
        if (low == "categorycooldown" || low == "catcd")     return "CategoryCooldown";
        if (low == "duration" || low == "dur")               return "Duration";
        if (low == "manacost" || low == "cost")              return "ManaCost";
        if (low == "manacostpct" || low == "costpct")        return "ManaCostPct";
        if (low == "procchance" || low == "proc")            return "ProcChance";
        if (low == "procsperminute" || low == "ppm")         return "ProcsPerMinute";
        if (low == "proccooldown" || low == "icd")           return "ProcCooldown";
        if (low == "stackamount" || low == "stacks")         return "StackAmount";
        if (low == "extracasts" || low == "extra")           return "ExtraCasts";
        if (low == "spcoeff.direct" || low == "spdirect")    return "SPCoeff.Direct";
        if (low == "spcoeff.dot" || low == "spdot")          return "SPCoeff.Dot";
        if (low == "apcoeff.direct" || low == "apdirect")    return "APCoeff.Direct";
        if (low == "apcoeff.dot" || low == "apdot")          return "APCoeff.Dot";
        if (low == "effect0.basepoints" || low == "bp0")     return "Effect0.BasePoints";
        if (low == "effect1.basepoints" || low == "bp1")     return "Effect1.BasePoints";
        if (low == "effect2.basepoints" || low == "bp2")     return "Effect2.BasePoints";
        if (low == "effect0.amplitude" || low == "amp0")     return "Effect0.Amplitude";
        if (low == "effect1.amplitude" || low == "amp1")     return "Effect1.Amplitude";
        if (low == "effect2.amplitude" || low == "amp2")     return "Effect2.Amplitude";
        if (low == "playersonly")                            return "PlayersOnly";
        return Trim(rawKey);
    }
}

ClassBalancingMgr* ClassBalancingMgr::instance()
{
    static ClassBalancingMgr instance;
    return &instance;
}

SpellProcEntry const* ClassBalancingMgr::GetSpellProcEntrySafe(SpellInfo const* spellInfo)
{
    if (!spellInfo) return nullptr;
    return GetProcEntryCompat(sSpellMgr, spellInfo, 0);
}

int64 ClassBalancingMgr::GetSpellProcCooldownMs(SpellProcEntry const* entry)
{
    if (!entry) return 0;
    return ExtractProcCooldownMs(entry->Cooldown);
}

std::string ClassBalancingMgr::GetActiveProfile() const
{
    std::shared_lock<std::shared_mutex> lock(_lock);
    return _activeProfile;
}

void ClassBalancingMgr::RefreshHasClassMultFlagLocked()
{
    bool any = false;
    for (auto const& cm : kClassMetas)
    {
        ClassMultData const& d = _classMults[cm.classId];
        if (std::fabs(d.Melee - 1.0) > 0.0001 || std::fabs(d.Direct - 1.0) > 0.0001 ||
            std::fabs(d.Dot - 1.0) > 0.0001   || std::fabs(d.Heal - 1.0) > 0.0001)
        {
            any = true;
            break;
        }
    }
    _hasAnyClassMult.store(any, std::memory_order_release);
}

void ClassBalancingMgr::LoadConfig(bool reloadFromConf)
{
    uint32 patchedCount = 0;
    size_t origSz = 0, procSz = 0, bonusSz = 0, poSz = 0, npcSz = 0;
    std::string activeProf, cfgDir;
    bool enabledNow = true;

    {
        std::unique_lock<std::shared_mutex> lock(_lock);

        if (reloadFromConf)
        {
            _enabled          = sConfigMgr->GetOption<bool>("ClassBalancing.Enable", true);
            _configDir        = sConfigMgr->GetOption<std::string>("ClassBalancing.ConfigDir", "configs/modules/class_balancing");
            _protectNPCs      = sConfigMgr->GetOption<bool>("ClassBalancing.ProtectNPCs", true);
            _forcePlayersOnly = sConfigMgr->GetOption<bool>("ClassBalancing.ForcePlayersOnly", false);
            _debugLog         = sConfigMgr->GetOption<bool>("ClassBalancing.DebugLog", false);

            std::string confProfile = Trim(sConfigMgr->GetOption<std::string>("ClassBalancing.ActiveProfile", ""));
            std::string lowerProfile = ToLower(confProfile);
            _activeProfile = (lowerProfile == "none" || lowerProfile == "off") ? "" : confProfile;

            for (auto const& cm : kClassMetas)
            {
                std::string pfx = std::string("ClassBalancing.Class.") + cm.confKey + ".";
                _classMults[cm.classId].Melee  = std::clamp(static_cast<double>(sConfigMgr->GetOption<float>(pfx + "Melee",  1.0f)), 0.05, 10.0);
                _classMults[cm.classId].Direct = std::clamp(static_cast<double>(sConfigMgr->GetOption<float>(pfx + "Direct", 1.0f)), 0.05, 10.0);
                _classMults[cm.classId].Dot    = std::clamp(static_cast<double>(sConfigMgr->GetOption<float>(pfx + "Dot",    1.0f)), 0.05, 10.0);
                _classMults[cm.classId].Heal   = std::clamp(static_cast<double>(sConfigMgr->GetOption<float>(pfx + "Heal",   1.0f)), 0.05, 10.0);
            }
            _liveOverrides.clear();
        }

        RefreshHasClassMultFlagLocked();
        RestoreAllLocked();
        enabledNow = _enabled;

        if (_enabled)
        {
            _patchedFieldsCount = 0;
            ApplyAllFromDirectoryLocked(_configDir);
            ApplyLiveOverridesLocked();
            RebuildAddonTooltipCacheLocked();
        }

        patchedCount = _patchedFieldsCount;
        origSz       = _originals.size();
        procSz       = _originalProcs.size();
        bonusSz      = _originalBonuses.size();
        poSz         = _playerOnlyRules.size();
        npcSz        = _npcCompensations.size();
        activeProf   = _activeProfile;
        cfgDir       = _configDir;
    }

    BroadcastAddonSync();

    if (!enabledNow)
    {
        LOG_INFO("module", ">> [ClassBalancing] Disabled via config. All spells, procs and coefficients restored to 3.3.5a defaults.");
    }
    else
    {
        LOG_INFO("module", ">> [ClassBalancing] Loaded {} modifications ({} RAM-patched spells, {} procs, {} bonus entries, {} PlayersOnly rules, {} NPC-guarded, active profile: '{}') from '{}'.",
            patchedCount, origSz, procSz, bonusSz, poSz, npcSz, activeProf.empty() ? "none" : activeProf, cfgDir);
    }
}

bool ClassBalancingMgr::ToggleEnabled()
{
    bool newState = false;
    {
        std::unique_lock<std::shared_mutex> lock(_lock);
        _enabled = !_enabled;
        newState = _enabled;
    }
    LoadConfig(false);
    return newState;
}

bool ClassBalancingMgr::SetOption(std::string const& key, std::string const& value, std::string& outMessage)
{
    std::string k = ToLower(Trim(key));
    std::string v = ToLower(Trim(value));

    auto parseBool = [&](bool cur, bool& out) -> bool
    {
        if (v.empty() || v == "toggle") { out = !cur; return true; }
        if (v == "1" || v == "on" || v == "true" || v == "yes") { out = true; return true; }
        if (v == "0" || v == "off" || v == "false" || v == "no") { out = false; return true; }
        return false;
    };

    bool needsReload = false;
    {
        std::unique_lock<std::shared_mutex> lock(_lock);
        if (k == "protectnpcs")
        {
            bool b = false;
            if (!parseBool(_protectNPCs, b)) { outMessage = "[ClassBalancing] Expected on/off/toggle."; return false; }
            _protectNPCs = b;
            needsReload = true;
            outMessage = std::string("[ClassBalancing] ProtectNPCs is now ") + (b ? "ON" : "OFF");
        }
        else if (k == "forceplayersonly")
        {
            bool b = false;
            if (!parseBool(_forcePlayersOnly, b)) { outMessage = "[ClassBalancing] Expected on/off/toggle."; return false; }
            _forcePlayersOnly = b;
            needsReload = true;
            outMessage = std::string("[ClassBalancing] ForcePlayersOnly is now ") + (b ? "ON" : "OFF");
        }
        else if (k == "debuglog")
        {
            bool b = false;
            if (!parseBool(_debugLog, b)) { outMessage = "[ClassBalancing] Expected on/off/toggle."; return false; }
            _debugLog = b;
            outMessage = std::string("[ClassBalancing] DebugLog is now ") + (b ? "ON" : "OFF");
        }
        else
        {
            outMessage = "[ClassBalancing] Unknown option '" + key + "'. Valid: protectnpcs, forceplayersonly, debuglog.";
            return false;
        }
    }

    if (needsReload) LoadConfig(false);
    else BroadcastAddonSync();
    return true;
}

bool ClassBalancingMgr::SetClassMultiplier(std::string const& classArg, std::string const& statArg, double value, bool resetMode, std::string& outMessage)
{
    std::string cLow = ToLower(Trim(classArg));
    std::string sLow = ToLower(Trim(statArg));
    double clamped = std::clamp(value, 0.05, 10.0);

    std::vector<uint8> targets;
    std::string targetLabel;
    if (cLow == "all")
    {
        for (auto const& cm : kClassMetas) targets.push_back(cm.classId);
        targetLabel = "All Classes";
    }
    else
    {
        for (auto const& cm : kClassMetas)
        {
            if (cLow == ToLower(cm.confKey) || cLow == cm.alias || cLow == std::to_string(cm.classId))
            {
                targets.push_back(cm.classId);
                targetLabel = cm.label;
                break;
            }
        }
    }

    if (targets.empty())
    {
        outMessage = "[ClassBalancing] Unknown class '" + classArg + "'. Use warrior, paladin, hunter, rogue, priest, dk, shaman, mage, warlock, druid, or all.";
        return false;
    }

    {
        std::unique_lock<std::shared_mutex> lock(_lock);
        for (uint8 cid : targets)
        {
            ClassMultData& d = _classMults[cid];
            if (resetMode || sLow == "reset") { d = ClassMultData{}; }
            else if (sLow == "all") { d.Melee = clamped; d.Direct = clamped; d.Dot = clamped; d.Heal = clamped; }
            else if (sLow == "melee")  { d.Melee = clamped; }
            else if (sLow == "direct") { d.Direct = clamped; }
            else if (sLow == "dot")    { d.Dot = clamped; }
            else if (sLow == "heal")   { d.Heal = clamped; }
            else
            {
                outMessage = "[ClassBalancing] Unknown stat '" + statArg + "'. Valid: melee, direct, dot, heal, all, reset.";
                return false;
            }
        }
        RefreshHasClassMultFlagLocked();
    }

    BroadcastAddonSync();
    if (resetMode || sLow == "reset")
        outMessage = "[ClassBalancing] Reset " + targetLabel + " global multipliers to 1.00x.";
    else
        outMessage = "[ClassBalancing] Set " + targetLabel + " (" + sLow + ") multiplier to " + FormatFloatVal(clamped, 2) + "x (Players/Bots/Pets only).";
    return true;
}

bool ClassBalancingMgr::ApplyLiveSpellEdit(uint32 spellId, std::string const& key, std::string const& expr, std::string& outMessage)
{
    SpellInfo const* spell = sSpellMgr->GetSpellInfo(spellId);
    if (!spell)
    {
        outMessage = "[ClassBalancing] Unknown Spell ID " + std::to_string(spellId) + ".";
        return false;
    }

    std::string normKey = NormalizeLiveKey(key);
    std::string cleanExpr = Trim(expr);
    if (normKey != "PlayersOnly")
    {
        MathOp testOp;
        if (!ParseMathExpr(cleanExpr, testOp))
        {
            outMessage = "[ClassBalancing] Invalid math expression '" + cleanExpr + "'. Use +N, -N, *N, or /N (e.g. *1.25, +0.15, *0.5).";
            return false;
        }
    }

    {
        std::unique_lock<std::shared_mutex> lock(_lock);
        auto& vec = _liveOverrides[spellId];
        bool replaced = false;
        for (auto& kv : vec)
        {
            if (kv.first == normKey) { kv.second = cleanExpr; replaced = true; break; }
        }
        if (!replaced)
            vec.emplace_back(normKey, cleanExpr);
    }

    LoadConfig(false);
    std::string sName = spell->SpellName[0] ? spell->SpellName[0] : "Unknown";
    outMessage = "[ClassBalancing] Live RAM edit applied -> [" + std::to_string(spellId) + "] " + sName + ": " + normKey + " = " + cleanExpr;
    return true;
}

bool ClassBalancingMgr::ResetLiveSpell(uint32 spellId, std::string& outMessage)
{
    {
        std::unique_lock<std::shared_mutex> lock(_lock);
        if (spellId == 0)
        {
            size_t cnt = _liveOverrides.size();
            _liveOverrides.clear();
            outMessage = "[ClassBalancing] Cleared all " + std::to_string(cnt) + " live RAM spell override(s) and reloaded .ini files.";
        }
        else
        {
            size_t removed = _liveOverrides.erase(spellId);
            outMessage = removed > 0
                ? ("[ClassBalancing] Cleared live RAM override on Spell " + std::to_string(spellId) + " and reloaded.")
                : ("[ClassBalancing] Spell " + std::to_string(spellId) + " had no live RAM override.");
        }
    }

    LoadConfig(false);
    return true;
}

bool ClassBalancingMgr::SaveLiveOverridesToProfile(std::string const& profileName, std::string& outMessage)
{
    std::string trimmed = Trim(profileName);
    if (trimmed.empty())
        trimmed = "live_overrides";

    if (trimmed.find("..") != std::string::npos || trimmed.find('/') != std::string::npos || trimmed.find('\\') != std::string::npos)
    {
        outMessage = "[ClassBalancing] Invalid profile name.";
        return false;
    }

    std::unordered_map<uint32, std::vector<std::pair<std::string, std::string>>> overridesCopy;
    std::string cfgDir;
    {
        std::shared_lock<std::shared_mutex> lock(_lock);
        overridesCopy = _liveOverrides;
        cfgDir = _configDir;
    }

    if (overridesCopy.empty())
    {
        outMessage = "[ClassBalancing] No live RAM spell edits to save. Use '.cb set <spellId> <key> <expr>' first.";
        return false;
    }

    fs::path profilesDir = fs::path(cfgDir) / "profiles";
    fs::create_directories(profilesDir);
    fs::path outPath = profilesDir / (trimmed + ".ini");

    std::ofstream out(outPath, std::ios::trunc);
    if (!out.is_open())
    {
        outMessage = "[ClassBalancing] Failed to write '" + outPath.string() + "'.";
        return false;
    }

    out << "################################################################################\n";
    out << "# mod-class-balancing — Saved Live RAM Profile: " << trimmed << "\n";
    out << "# Activate anytime with: .cb profile " << trimmed << "\n";
    out << "################################################################################\n\n";

    std::vector<uint32> sortedIds;
    sortedIds.reserve(overridesCopy.size());
    for (auto const& kv : overridesCopy) sortedIds.push_back(kv.first);
    std::sort(sortedIds.begin(), sortedIds.end());

    for (uint32 sid : sortedIds)
    {
        SpellInfo const* sp = sSpellMgr->GetSpellInfo(sid);
        std::string nm = (sp && sp->SpellName[0]) ? sp->SpellName[0] : "Unknown Spell";
        out << "# " << nm << "\n";
        out << "[" << sid << "]\n";
        for (auto const& [k, v] : overridesCopy[sid])
            out << k << " = " << v << "\n";
        out << "\n";
    }
    out.close();

    outMessage = "[ClassBalancing] Saved " + std::to_string(sortedIds.size()) + " live spell override(s) to '" + outPath.string() + "'. Activate with '.cb profile " + trimmed + "'.";
    BroadcastAddonSync();
    return true;
}

std::vector<std::string> ClassBalancingMgr::GetAvailableProfiles() const
{
    std::string cfgDir;
    {
        std::shared_lock<std::shared_mutex> lock(_lock);
        cfgDir = _configDir;
    }

    std::set<std::string> found;
    fs::path profilesDir = fs::path(cfgDir) / "profiles";

    if (fs::exists(profilesDir) && fs::is_directory(profilesDir))
    {
        for (auto const& entry : fs::directory_iterator(profilesDir))
        {
            if (entry.is_regular_file() && entry.path().extension() == ".ini")
                found.insert(entry.path().stem().string());
            else if (entry.is_directory())
                found.insert(entry.path().filename().string());
        }
    }

    return std::vector<std::string>(found.begin(), found.end());
}

bool ClassBalancingMgr::SetActiveProfile(std::string const& profileName, std::string& outMessage)
{
    std::string trimmed = Trim(profileName);
    std::string lower = ToLower(trimmed);

    if (trimmed.empty() || lower == "off" || lower == "none")
    {
        {
            std::unique_lock<std::shared_mutex> lock(_lock);
            _activeProfile.clear();
        }
        LoadConfig(false);
        outMessage = "[ClassBalancing] Active profile cleared (none). Reloaded base .ini files.";
        return true;
    }

    if (trimmed.find("..") != std::string::npos ||
        trimmed.find('/') != std::string::npos ||
        trimmed.find('\\') != std::string::npos)
    {
        outMessage = "[ClassBalancing] Invalid profile name.";
        return false;
    }

    std::string cfgDir;
    {
        std::shared_lock<std::shared_mutex> lock(_lock);
        cfgDir = _configDir;
    }

    fs::path profilesDir = fs::path(cfgDir) / "profiles";
    fs::path profileFile = profilesDir / (trimmed + ".ini");
    fs::path profileFolder = profilesDir / trimmed;

    bool existsAsFile = fs::exists(profileFile) && fs::is_regular_file(profileFile);
    bool existsAsFolder = fs::exists(profileFolder) && fs::is_directory(profileFolder);

    if (!existsAsFile && !existsAsFolder)
    {
        outMessage = "[ClassBalancing] Profile '" + trimmed + "' not found in '" + profilesDir.string() + "'.";
        return false;
    }

    {
        std::unique_lock<std::shared_mutex> lock(_lock);
        _activeProfile = trimmed;
    }
    LoadConfig(false);

    uint32 cnt = 0;
    {
        std::shared_lock<std::shared_mutex> lock(_lock);
        cnt = _patchedFieldsCount;
    }
    outMessage = "[ClassBalancing] Switched active profile to '" + trimmed + "' and reloaded (" + std::to_string(cnt) + " modifications active).";
    return true;
}

void ClassBalancingMgr::BackupSpell(SpellInfo const* spellInfo)
{
    if (!spellInfo || _originals.count(spellInfo->Id))
        return;

    OriginalSpellData data;
    for (uint8 i = 0; i < MAX_SPELL_EFFECTS; ++i)
    {
        data.BasePoints[i] = spellInfo->Effects[i].BasePoints;
        data.Amplitude[i] = spellInfo->Effects[i].Amplitude;
    }
    data.RecoveryTime = spellInfo->RecoveryTime;
    data.CategoryRecoveryTime = spellInfo->CategoryRecoveryTime;
    data.ManaCost = spellInfo->ManaCost;
    data.ManaCostPercentage = spellInfo->ManaCostPercentage;
    data.ProcChance = spellInfo->ProcChance;
    data.StackAmount = spellInfo->StackAmount;

    _originals[spellInfo->Id] = data;
}

void ClassBalancingMgr::BackupSpellBonus(uint32 bonusSpellId, SpellBonusEntry const* entry)
{
    if (!bonusSpellId || !entry || _originalBonuses.count(bonusSpellId))
        return;
    _originalBonuses[bonusSpellId] = *entry;
}

void ClassBalancingMgr::BackupSpellProc(uint32 spellId, SpellProcEntry const* entry)
{
    if (!spellId || !entry || _originalProcs.count(spellId))
        return;
    _originalProcs[spellId] = *entry;
}

void ClassBalancingMgr::RestoreAll()
{
    std::unique_lock<std::shared_mutex> lock(_lock);
    RestoreAllLocked();
}

void ClassBalancingMgr::RestoreAllLocked()
{
    _playerOnlyRules.clear();
    _npcCompensations.clear();
    _touchedSpellIds.clear();
    _zeroCooldownSpellIds.clear();
    _addonTooltipLines.clear();

    for (auto const& [spellId, data] : _originals)
    {
        SpellInfo* spellInfo = const_cast<SpellInfo*>(sSpellMgr->GetSpellInfo(spellId));
        if (!spellInfo)
            continue;

        for (uint8 i = 0; i < MAX_SPELL_EFFECTS; ++i)
        {
            spellInfo->Effects[i].BasePoints = data.BasePoints[i];
            spellInfo->Effects[i].Amplitude = data.Amplitude[i];
        }
        spellInfo->RecoveryTime = data.RecoveryTime;
        spellInfo->CategoryRecoveryTime = data.CategoryRecoveryTime;
        spellInfo->ManaCost = data.ManaCost;
        spellInfo->ManaCostPercentage = data.ManaCostPercentage;
        spellInfo->ProcChance = data.ProcChance;
        spellInfo->StackAmount = data.StackAmount;
    }

    for (auto const& [bonusSpellId, origBonus] : _originalBonuses)
    {
        if (SpellBonusEntry const* entry = sSpellMgr->GetSpellBonusData(bonusSpellId))
            *const_cast<SpellBonusEntry*>(entry) = origBonus;
    }

    for (auto const& [spellId, origProc] : _originalProcs)
    {
        if (SpellInfo const* spellInfo = sSpellMgr->GetSpellInfo(spellId))
            if (SpellProcEntry const* entry = GetSpellProcEntrySafe(spellInfo))
                *const_cast<SpellProcEntry*>(entry) = origProc;
    }
}

void ClassBalancingMgr::ApplyAllFromDirectory(std::string const& rootDir)
{
    std::unique_lock<std::shared_mutex> lock(_lock);
    ApplyAllFromDirectoryLocked(rootDir);
}

void ClassBalancingMgr::ApplyAllFromDirectoryLocked(std::string const& rootDir)
{
    fs::path rootPath(rootDir);
    if (!fs::exists(rootPath) || !fs::is_directory(rootPath))
    {
        LOG_WARN("module", ">> [ClassBalancing] Config directory '{}' not found. Use '.cb export' to generate it.", rootDir);
        return;
    }

    for (auto const& entry : fs::recursive_directory_iterator(rootPath))
    {
        if (!entry.is_regular_file() || entry.path().extension() != ".ini")
            continue;

        fs::path relPath = fs::relative(entry.path(), rootPath);
        if (!relPath.empty() && ToLower(relPath.begin()->string()) == "profiles")
            continue;

        ParseIniFile(entry.path().string());
    }

    if (!_activeProfile.empty())
    {
        fs::path profilesDir = rootPath / "profiles";
        fs::path profileFile = profilesDir / (_activeProfile + ".ini");
        fs::path profileFolder = profilesDir / _activeProfile;

        bool loadedAny = false;
        if (fs::exists(profileFile) && fs::is_regular_file(profileFile))
        {
            ParseIniFile(profileFile.string());
            loadedAny = true;
        }

        if (fs::exists(profileFolder) && fs::is_directory(profileFolder))
        {
            for (auto const& entry : fs::recursive_directory_iterator(profileFolder))
                if (entry.is_regular_file() && entry.path().extension() == ".ini")
                    ParseIniFile(entry.path().string());
            loadedAny = true;
        }

        if (!loadedAny)
            LOG_WARN("module", ">> [ClassBalancing] Configured ActiveProfile '{}' was not found in '{}'.", _activeProfile, profilesDir.string());
    }
}

void ClassBalancingMgr::ApplyLiveOverridesLocked()
{
    for (auto const& [spellId, entries] : _liveOverrides)
    {
        if (!entries.empty())
            ProcessSpellBlock(spellId, entries, "<live-ram>");
    }
}

void ClassBalancingMgr::ParseIniFile(std::string const& filePath)
{
    std::ifstream file(filePath);
    if (!file.is_open())
        return;

    uint32 currentSpellId = 0;
    std::vector<std::pair<std::string, std::string>> currentEntries;
    std::string rawLine;

    while (std::getline(file, rawLine))
    {
        std::string line = StripComment(rawLine);
        if (line.empty())
            continue;

        if (line.front() == '[' && line.back() == ']')
        {
            if (currentSpellId != 0 && !currentEntries.empty())
                ProcessSpellBlock(currentSpellId, currentEntries, filePath);

            currentEntries.clear();
            std::string idStr = Trim(line.substr(1, line.size() - 2));
            try { currentSpellId = static_cast<uint32>(std::stoul(idStr)); }
            catch (...) { currentSpellId = 0; }
            continue;
        }

        if (currentSpellId == 0) continue;

        size_t eqPos = line.find('=');
        if (eqPos == std::string::npos) continue;

        currentEntries.emplace_back(Trim(line.substr(0, eqPos)), Trim(line.substr(eqPos + 1)));
    }

    if (currentSpellId != 0 && !currentEntries.empty())
        ProcessSpellBlock(currentSpellId, currentEntries, filePath);
}

void ClassBalancingMgr::ProcessSpellBlock(uint32 spellId, std::vector<std::pair<std::string, std::string>> const& entries, std::string const& filePath)
{
    SpellInfo const* constSpell = sSpellMgr->GetSpellInfo(spellId);
    if (!constSpell)
    {
        LOG_WARN("module", ">> [ClassBalancing] Unknown SpellID {} in '{}'.", spellId, filePath);
        return;
    }

    bool explicitPlayersOnly = false;
    for (auto const& [key, val] : entries)
    {
        if (key == "PlayersOnly")
        {
            std::string lowerVal = ToLower(val);
            explicitPlayersOnly = (lowerVal == "true" || lowerVal == "1" || lowerVal == "yes");
        }
    }

    bool ramPatchedAny = false;
    bool touchedAny = false;

    for (auto const& [key, expr] : entries)
    {
        if (key == "PlayersOnly") continue;

        MathOp mathOp;
        if (!ParseMathExpr(expr, mathOp)) continue;

        if (IsCoefficientKey(key))
        {
            if (ApplyCoefficientOperation(constSpell, key, mathOp, explicitPlayersOnly || _forcePlayersOnly))
            {
                ++_patchedFieldsCount;
                touchedAny = true;
            }
            continue;
        }

        if (key == "DamageMod")
        {
            _playerOnlyRules[spellId].directDamageOps.push_back(mathOp);
            _playerOnlyRules[spellId].dotDamageOps.push_back(mathOp);
            ++_patchedFieldsCount; touchedAny = true; continue;
        }
        if (key == "DirectDamageMod")
        {
            _playerOnlyRules[spellId].directDamageOps.push_back(mathOp);
            ++_patchedFieldsCount; touchedAny = true; continue;
        }
        if (key == "DotDamageMod")
        {
            _playerOnlyRules[spellId].dotDamageOps.push_back(mathOp);
            ++_patchedFieldsCount; touchedAny = true; continue;
        }
        if (key == "HealMod")
        {
            _playerOnlyRules[spellId].healOps.push_back(mathOp);
            ++_patchedFieldsCount; touchedAny = true; continue;
        }
        if (key == "Duration")
        {
            _playerOnlyRules[spellId].durationOps.push_back(mathOp);
            ++_patchedFieldsCount; touchedAny = true; continue;
        }
        if (key == "ExtraCasts")
        {
            PlayerOnlyRule& rule = _playerOnlyRules[spellId];
            uint32 updated = ComputeMath<uint32>(rule.extraCasts, mathOp.op, mathOp.operand, false);
            rule.extraCasts = std::min<uint32>(MAX_EXTRA_CASTS, updated);
            ++_patchedFieldsCount; touchedAny = true; continue;
        }

        int8 effIdx = GetBasePointsEffectIndex(key);
        if (effIdx != -1 && (explicitPlayersOnly || _forcePlayersOnly))
        {
            SpellEffectInfo const& eff = constSpell->Effects[effIdx];
            if (IsDirectDamageEffect(eff))
            {
                _playerOnlyRules[spellId].directDamageOps.push_back(mathOp);
                ++_patchedFieldsCount; touchedAny = true; continue;
            }
            if (IsDotEffect(eff))
            {
                _playerOnlyRules[spellId].dotDamageOps.push_back(mathOp);
                ++_patchedFieldsCount; touchedAny = true; continue;
            }
            if (IsHealEffect(eff))
            {
                _playerOnlyRules[spellId].healOps.push_back(mathOp);
                ++_patchedFieldsCount; touchedAny = true; continue;
            }
        }

        if (explicitPlayersOnly) continue;

        BackupSpell(constSpell);
        SpellInfo* spellInfo = const_cast<SpellInfo*>(constSpell);
        if (ApplyOperation(spellInfo, key, expr))
        {
            ++_patchedFieldsCount;
            ramPatchedAny = true;
            touchedAny = true;
        }
    }

    if (touchedAny)
    {
        _touchedSpellIds.insert(spellId);
        auto origIt = _originals.find(spellId);
        if (origIt != _originals.end())
        {
            OriginalSpellData const& orig = origIt->second;
            if ((orig.RecoveryTime > 0 && constSpell->RecoveryTime == 0) ||
                (orig.CategoryRecoveryTime > 0 && constSpell->CategoryRecoveryTime == 0))
                _zeroCooldownSpellIds.insert(spellId);
        }
    }

    if (ramPatchedAny && _protectNPCs)
        BuildNpcCompensation(spellId, constSpell);
}

void ClassBalancingMgr::RebuildAddonTooltipCacheLocked()
{
    _addonTooltipLines.clear();

    for (uint32 spellId : _touchedSpellIds)
    {
        SpellInfo const* spell = sSpellMgr->GetSpellInfo(spellId);
        if (!spell) continue;

        std::vector<std::string> lines;

        auto origIt = _originals.find(spellId);
        if (origIt != _originals.end())
        {
            OriginalSpellData const& orig = origIt->second;
            for (uint8 i = 0; i < MAX_SPELL_EFFECTS; ++i)
            {
                if (!spell->Effects[i].IsEffect()) continue;
                if (spell->Effects[i].BasePoints != orig.BasePoints[i])
                    lines.push_back(GetShortEffectLabel(spell->Effects[i], i) + ": " + std::to_string(spell->Effects[i].BasePoints) +
                                    " (Orig: " + std::to_string(orig.BasePoints[i]) + ")");
                if (spell->Effects[i].Amplitude != orig.Amplitude[i])
                    lines.push_back("Tick Interval: " + FormatSeconds(spell->Effects[i].Amplitude) +
                                    " (Orig: " + FormatSeconds(orig.Amplitude[i]) + ")");
            }
            if (spell->RecoveryTime != orig.RecoveryTime)
                lines.push_back("Cooldown: " + FormatSeconds(spell->RecoveryTime) + " (Orig: " + FormatSeconds(orig.RecoveryTime) + ")");
            if (spell->CategoryRecoveryTime != orig.CategoryRecoveryTime)
                lines.push_back("Category CD: " + FormatSeconds(spell->CategoryRecoveryTime) + " (Orig: " + FormatSeconds(orig.CategoryRecoveryTime) + ")");
            if (spell->ManaCost != orig.ManaCost)
                lines.push_back("Cost: " + std::to_string(spell->ManaCost) + " (Orig: " + std::to_string(orig.ManaCost) + ")");
            if (spell->ManaCostPercentage != orig.ManaCostPercentage)
                lines.push_back("Mana Cost: " + std::to_string(spell->ManaCostPercentage) + "% (Orig: " + std::to_string(orig.ManaCostPercentage) + "%)");
            if (spell->StackAmount != orig.StackAmount)
                lines.push_back("Max Stacks: " + std::to_string(spell->StackAmount) + " (Orig: " + std::to_string(orig.StackAmount) + ")");
        }

        bool reportedProcChance = false;
        auto origProcIt = _originalProcs.find(spellId);
        if (origProcIt != _originalProcs.end())
        {
            if (SpellProcEntry const* curProc = GetSpellProcEntrySafe(spell))
            {
                SpellProcEntry const& origProc = origProcIt->second;
                if (std::fabs(curProc->Chance - origProc.Chance) > 0.001f)
                {
                    lines.push_back("Proc Chance: " + FormatFloatVal(curProc->Chance, 1) + "% (Orig: " + FormatFloatVal(origProc.Chance, 1) + "%)");
                    reportedProcChance = true;
                }
                if (std::fabs(curProc->ProcsPerMinute - origProc.ProcsPerMinute) > 0.001f)
                    lines.push_back("PPM: " + FormatFloatVal(curProc->ProcsPerMinute, 2) + " (Orig: " + FormatFloatVal(origProc.ProcsPerMinute, 2) + ")");
                int64 origIcd = GetSpellProcCooldownMs(&origProc);
                int64 curIcd = GetSpellProcCooldownMs(curProc);
                if (curIcd != origIcd)
                    lines.push_back("Internal CD: " + FormatSeconds(curIcd) + " (Orig: " + FormatSeconds(origIcd) + ")");
            }
        }

        if (!reportedProcChance && origIt != _originals.end() && spell->ProcChance != origIt->second.ProcChance)
            lines.push_back("Proc Chance: " + std::to_string(spell->ProcChance) + "% (Orig: " + std::to_string(origIt->second.ProcChance) + "%)");

        uint32 bonusId = 0;
        if (SpellBonusEntry const* curBonus = ResolveSpellBonusEntry(spellId, bonusId))
        {
            auto origBonusIt = _originalBonuses.find(bonusId);
            if (origBonusIt != _originalBonuses.end())
            {
                SpellBonusEntry const& origBonus = origBonusIt->second;
                if (std::fabs(curBonus->direct_damage - origBonus.direct_damage) > 0.0001f)
                    lines.push_back("SP Coeff (Direct): " + FormatFloatVal(curBonus->direct_damage, 3) + " (Orig: " + FormatFloatVal(origBonus.direct_damage, 3) + ")");
                if (std::fabs(curBonus->dot_damage - origBonus.dot_damage) > 0.0001f)
                    lines.push_back("SP Coeff (DoT): " + FormatFloatVal(curBonus->dot_damage, 3) + " (Orig: " + FormatFloatVal(origBonus.dot_damage, 3) + ")");
                if (std::fabs(curBonus->ap_bonus - origBonus.ap_bonus) > 0.0001f)
                    lines.push_back("AP Coeff (Direct): " + FormatFloatVal(curBonus->ap_bonus, 3) + " (Orig: " + FormatFloatVal(origBonus.ap_bonus, 3) + ")");
                if (std::fabs(curBonus->ap_dot_bonus - origBonus.ap_dot_bonus) > 0.0001f)
                    lines.push_back("AP Coeff (DoT): " + FormatFloatVal(curBonus->ap_dot_bonus, 3) + " (Orig: " + FormatFloatVal(origBonus.ap_dot_bonus, 3) + ")");
            }
        }

        auto hookIt = _playerOnlyRules.find(spellId);
        if (hookIt != _playerOnlyRules.end())
        {
            PlayerOnlyRule const& rule = hookIt->second;
            if (!rule.directDamageOps.empty()) lines.push_back("Direct Damage: " + FormatMathOps(rule.directDamageOps) + " (Players)");
            if (!rule.dotDamageOps.empty())    lines.push_back("DoT Damage: " + FormatMathOps(rule.dotDamageOps) + " (Players)");
            if (!rule.healOps.empty())         lines.push_back("Healing: " + FormatMathOps(rule.healOps) + " (Players)");
            if (!rule.durationOps.empty())     lines.push_back("Duration: " + FormatMathOps(rule.durationOps) + " (Players)");
            if (rule.extraCasts > 0)           lines.push_back("Extra Casts/Hits: +" + std::to_string(rule.extraCasts) + " (Players)");
            if (std::fabs(rule.extraSpDirect) > 0.0001) lines.push_back("SP Coeff (Direct): " + FormatFloatVal(rule.extraSpDirect, 3, true));
            if (std::fabs(rule.extraSpDot) > 0.0001)    lines.push_back("SP Coeff (DoT): " + FormatFloatVal(rule.extraSpDot, 3, true));
            if (std::fabs(rule.extraApDirect) > 0.0001) lines.push_back("AP Coeff (Direct): " + FormatFloatVal(rule.extraApDirect, 3, true));
            if (std::fabs(rule.extraApDot) > 0.0001)    lines.push_back("AP Coeff (DoT): " + FormatFloatVal(rule.extraApDot, 3, true));
        }

        if (!lines.empty())
            _addonTooltipLines[spellId] = std::move(lines);
    }
}

void ClassBalancingMgr::RegisterAddonSubscriber(Player* player)
{
    if (!player || IsLikelyBotPlayer(player))
        return;

    {
        std::unique_lock<std::shared_mutex> lock(_lock);
        _addonSubscribers.insert(player->GetGUID());
    }
    SendAddonSyncToPlayer(player);
}

void ClassBalancingMgr::UnregisterAddonSubscriber(ObjectGuid guid)
{
    std::unique_lock<std::shared_mutex> lock(_lock);
    _addonSubscribers.erase(guid);
}

void ClassBalancingMgr::SendAddonPacket(Player* player, std::string const& payload) const
{
    if (!player || !player->IsInWorld() || !player->GetSession() || IsLikelyBotPlayer(player))
        return;

    std::string fullMsg = std::string(ADDON_PREFIX) + "\t" + payload;
    WorldPacket data(SMSG_MESSAGECHAT, 32 + fullMsg.size());
    data << uint8(CHAT_MSG_WHISPER);
    data << int32(LANG_ADDON);
    data << player->GetGUID();
    data << uint32(0);
    data << player->GetGUID();
    data << uint32(fullMsg.size() + 1);
    data << fullMsg;
    data << uint8(0);
    player->SendDirectMessage(&data);
}

void ClassBalancingMgr::BuildSyncPacketsForPlayerLocked(bool isAdmin, std::vector<std::string>& outPackets) const
{
    outPackets.clear();

    // 1. Module STATE packet
    {
        std::ostringstream oss;
        oss << "STATE|" << (_enabled ? 1 : 0) << "|" << (_protectNPCs ? 1 : 0)
            << "|" << (_forcePlayersOnly ? 1 : 0) << "|" << (_debugLog ? 1 : 0)
            << "|" << (isAdmin ? 1 : 0) << "|" << _patchedFieldsCount
            << "|" << _addonTooltipLines.size() << "|" << _liveOverrides.size()
            << "|" << _activeProfile;
        outPackets.push_back(oss.str());
    }

    // 2. Class-wide multipliers
    for (auto const& cm : kClassMetas)
    {
        ClassMultData const& d = _classMults[cm.classId];
        std::ostringstream oss;
        oss << std::fixed << std::setprecision(2)
            << "CLSMULT|" << static_cast<uint32>(cm.classId)
            << "|" << d.Melee << "|" << d.Direct << "|" << d.Dot << "|" << d.Heal;
        outPackets.push_back(oss.str());
    }

    // 3. Tooltip cache (100% backwards-compatible CLEAR / B| / END|)
    outPackets.push_back("CLEAR");
    if (!_enabled || _addonTooltipLines.empty())
    {
        outPackets.push_back("END|0");
        return;
    }

    std::string batch = "B|";
    bool hasBatchData = false;
    for (auto const& [spellId, lines] : _addonTooltipLines)
    {
        for (std::string const& line : lines)
        {
            std::string entry = std::to_string(spellId) + "=" + line;
            if (hasBatchData && (batch.size() + 1 + entry.size() > ADDON_MAX_PAYLOAD))
            {
                outPackets.push_back(batch);
                batch = "B|";
                hasBatchData = false;
            }
            if (hasBatchData) batch.push_back('^');
            batch += entry;
            hasBatchData = true;
        }
    }
    if (hasBatchData)
        outPackets.push_back(batch);

    outPackets.push_back("END|" + std::to_string(_addonTooltipLines.size()));
}

void ClassBalancingMgr::SendAddonSyncToPlayer(Player* player) const
{
    if (!player || !player->IsInWorld() || !player->GetSession() || IsLikelyBotPlayer(player))
        return;

    bool isAdmin = player->GetSession()->GetSecurity() >= SEC_ADMINISTRATOR;
    std::vector<std::string> packets;
    {
        std::shared_lock<std::shared_mutex> lock(_lock);
        BuildSyncPacketsForPlayerLocked(isAdmin, packets);
    }

    // Profiles list (filesystem scan outside lock)
    std::vector<std::string> profs = GetAvailableProfiles();
    std::string profPayload = "PROFILES|";
    for (size_t i = 0; i < profs.size() && profPayload.size() < 190; ++i)
    {
        if (i > 0) profPayload.push_back(',');
        profPayload += profs[i];
    }

    for (std::string const& pkt : packets)
        SendAddonPacket(player, pkt);
    SendAddonPacket(player, profPayload);
}

void ClassBalancingMgr::SendAddonInspectToPlayer(Player* player, uint32 spellId) const
{
    if (!player || !player->IsInWorld() || !player->GetSession() || IsLikelyBotPlayer(player))
        return;

    bool subscribed = false;
    {
        std::shared_lock<std::shared_mutex> lock(_lock);
        subscribed = (_addonSubscribers.count(player->GetGUID()) > 0);
    }
    if (!subscribed)
        return;

    std::vector<std::string> lines = InspectSpell(spellId);
    SpellInfo const* sp = sSpellMgr->GetSpellInfo(spellId);
    std::string sName = (sp && sp->SpellName[0]) ? sp->SpellName[0] : "Unknown";

    SendAddonPacket(player, "INSP|CLEAR");
    for (std::string const& ln : lines)
    {
        std::string safe = ln;
        for (char& ch : safe) if (ch == '|' || ch == '\t' || ch == '\r' || ch == '\n') ch = ' ';
        if (safe.size() > 195u) safe.resize(195u);
        SendAddonPacket(player, "INSP|L|" + safe);
    }
    SendAddonPacket(player, "INSP|END|" + std::to_string(spellId) + "|" + sName);
}

void ClassBalancingMgr::BroadcastAddonSync()
{
    std::vector<ObjectGuid> subs;
    {
        std::shared_lock<std::shared_mutex> lock(_lock);
        if (_addonSubscribers.empty())
            return;
        subs.assign(_addonSubscribers.begin(), _addonSubscribers.end());
    }

    std::vector<ObjectGuid> stale;
    for (ObjectGuid const& guid : subs)
    {
        if (Player* player = ObjectAccessor::FindPlayer(guid))
            SendAddonSyncToPlayer(player);
        else
            stale.push_back(guid);
    }

    if (!stale.empty())
    {
        std::unique_lock<std::shared_mutex> lock(_lock);
        for (ObjectGuid const& g : stale)
            _addonSubscribers.erase(g);
    }
}

bool ClassBalancingMgr::ApplyCoefficientOperation(SpellInfo const* spellInfo, std::string const& key, MathOp const& mathOp, bool usePlayerOnlyHook)
{
    uint32 bonusId = 0;
    SpellBonusEntry const* constBonus = ResolveSpellBonusEntry(spellInfo->Id, bonusId);

    auto getFieldPtr = [&key](SpellBonusEntry* entry) -> float*
    {
        if (!entry) return nullptr;
        if (key == "SPCoeff.Direct") return &entry->direct_damage;
        if (key == "SPCoeff.Dot")    return &entry->dot_damage;
        if (key == "APCoeff.Direct") return &entry->ap_bonus;
        if (key == "APCoeff.Dot")    return &entry->ap_dot_bonus;
        return nullptr;
    };

    float currentExplicitVal = -1.0f;
    if (constBonus)
        if (float const* fp = getFieldPtr(const_cast<SpellBonusEntry*>(constBonus)))
            currentExplicitVal = *fp;

    if (!usePlayerOnlyHook && constBonus && currentExplicitVal >= 0.0f)
    {
        BackupSpellBonus(bonusId, constBonus);
        SpellBonusEntry* mutableBonus = const_cast<SpellBonusEntry*>(constBonus);
        float* targetField = getFieldPtr(mutableBonus);

        double updated = ComputeFloatMath(static_cast<double>(*targetField), mathOp.op, mathOp.operand, false);
        *targetField = static_cast<float>(updated);

        if (_debugLog)
            LOG_INFO("module", ">> [ClassBalancing] SpellBonus #{} (via {}): {} -> {:.3f}", bonusId, spellInfo->Id, key, *targetField);
        return true;
    }

    bool isSp = (key == "SPCoeff.Direct" || key == "SPCoeff.Dot");
    bool isDot = (key == "SPCoeff.Dot" || key == "APCoeff.Dot");

    double delta = 0.0;
    if (mathOp.op == '+') delta = mathOp.operand;
    else if (mathOp.op == '-') delta = -mathOp.operand;
    else
    {
        double baseline = (currentExplicitVal >= 0.0f)
            ? static_cast<double>(currentExplicitVal)
            : (isSp ? EstimateDefaultSpCoeff(spellInfo, isDot) : 0.0);
        delta = ComputeFloatMath(baseline, mathOp.op, mathOp.operand, false) - baseline;
    }

    PlayerOnlyRule& rule = _playerOnlyRules[spellInfo->Id];
    if (key == "SPCoeff.Direct")      rule.extraSpDirect += delta;
    else if (key == "SPCoeff.Dot")    rule.extraSpDot += delta;
    else if (key == "APCoeff.Direct") rule.extraApDirect += delta;
    else if (key == "APCoeff.Dot")    rule.extraApDot += delta;

    if (_debugLog)
        LOG_INFO("module", ">> [ClassBalancing] [PlayersOnly Coeff] Spell {} ({}): {} delta {:+.3f}", spellInfo->Id, spellInfo->SpellName[0], key, delta);

    return true;
}

void ClassBalancingMgr::BuildNpcCompensation(uint32 spellId, SpellInfo const* patchedSpell)
{
    auto it = _originals.find(spellId);
    if (it == _originals.end() || !patchedSpell) return;

    OriginalSpellData const& orig = it->second;
    NpcCompensation comp;
    bool needed = false;

    for (uint8 i = 0; i < MAX_SPELL_EFFECTS; ++i)
    {
        int32 origBp = orig.BasePoints[i];
        int32 newBp = patchedSpell->Effects[i].BasePoints;
        if (origBp <= 0 || newBp <= 0 || origBp == newBp) continue;

        double ratio = static_cast<double>(origBp) / static_cast<double>(newBp);
        SpellEffectInfo const& eff = patchedSpell->Effects[i];

        if (IsDirectDamageEffect(eff))      { comp.directMultiplier = ratio; needed = true; }
        else if (IsDotEffect(eff))          { comp.dotMultiplier = ratio; needed = true; }
        else if (IsHealEffect(eff))         { comp.healMultiplier = ratio; needed = true; }
    }

    if (needed) _npcCompensations[spellId] = comp;
}

std::vector<std::string> ClassBalancingMgr::InspectSpell(uint32 spellId) const
{
    std::shared_lock<std::shared_mutex> lock(_lock);

    std::vector<std::string> lines;
    SpellInfo const* spell = sSpellMgr->GetSpellInfo(spellId);
    if (!spell)
    {
        lines.push_back("[ClassBalancing] Spell ID " + std::to_string(spellId) + " not found.");
        return lines;
    }

    std::string name = spell->SpellName[0] ? spell->SpellName[0] : "Unknown Spell";
    std::string rank = (spell->Rank[0] && spell->Rank[0][0] != '\0') ? (" (" + std::string(spell->Rank[0]) + ")") : "";

    auto origIt = _originals.find(spellId);
    OriginalSpellData orig;
    if (origIt != _originals.end()) orig = origIt->second;
    else
    {
        for (uint8 i = 0; i < MAX_SPELL_EFFECTS; ++i) { orig.BasePoints[i] = spell->Effects[i].BasePoints; orig.Amplitude[i] = spell->Effects[i].Amplitude; }
        orig.RecoveryTime = spell->RecoveryTime; orig.CategoryRecoveryTime = spell->CategoryRecoveryTime;
        orig.ManaCost = spell->ManaCost; orig.ManaCostPercentage = spell->ManaCostPercentage;
        orig.ProcChance = spell->ProcChance; orig.StackAmount = spell->StackAmount;
    }

    lines.push_back("============================================================");
    lines.push_back("[ClassBalancing] Inspect [" + std::to_string(spellId) + "] " + name + rank +
                    " | Module: " + (_enabled ? "ON" : "OFF") +
                    " | Profile: " + (_activeProfile.empty() ? "none" : _activeProfile));
    lines.push_back("------------------------------------------------------------");

    for (uint8 i = 0; i < MAX_SPELL_EFFECTS; ++i)
    {
        if (!spell->Effects[i].IsEffect()) continue;
        lines.push_back(FormatFieldLine("Effect" + std::to_string(i) + ".BasePoints", orig.BasePoints[i], spell->Effects[i].BasePoints));
        if (orig.Amplitude[i] > 0 || spell->Effects[i].Amplitude > 0)
            lines.push_back(FormatFieldLine("Effect" + std::to_string(i) + ".Amplitude", orig.Amplitude[i], spell->Effects[i].Amplitude, " ms"));
    }

    if (orig.RecoveryTime > 0 || spell->RecoveryTime > 0)
        lines.push_back(FormatFieldLine("Cooldown", orig.RecoveryTime, spell->RecoveryTime, " ms"));
    if (orig.CategoryRecoveryTime > 0 || spell->CategoryRecoveryTime > 0)
        lines.push_back(FormatFieldLine("CategoryCooldown", orig.CategoryRecoveryTime, spell->CategoryRecoveryTime, " ms"));
    if (spell->GetMaxDuration() > 0)
        lines.push_back("  Base Duration: " + std::to_string(spell->GetMaxDuration()) + " ms");
    if (orig.ManaCost > 0 || spell->ManaCost > 0)
        lines.push_back(FormatFieldLine("ManaCost", orig.ManaCost, spell->ManaCost));
    if (orig.ManaCostPercentage > 0 || spell->ManaCostPercentage > 0)
        lines.push_back(FormatFieldLine("ManaCostPct", orig.ManaCostPercentage, spell->ManaCostPercentage, "%"));
    if (orig.ProcChance != spell->ProcChance || (spell->ProcChance > 0 && spell->ProcChance <= 100))
        lines.push_back(FormatFieldLine("ProcChance (SpellInfo)", orig.ProcChance, spell->ProcChance, "%"));
    if (orig.StackAmount > 1 || spell->StackAmount > 1)
        lines.push_back(FormatFieldLine("StackAmount", orig.StackAmount, spell->StackAmount));

    if (SpellProcEntry const* curProc = GetSpellProcEntrySafe(spell))
    {
        SpellProcEntry origProc = *curProc;
        auto origProcIt = _originalProcs.find(spellId);
        if (origProcIt != _originalProcs.end()) origProc = origProcIt->second;

        lines.push_back("  [SpellProc RAM (Active Combat Roll)]");
        std::ostringstream ossChance;
        ossChance << std::fixed << std::setprecision(2) << "    Chance: " << curProc->Chance << "%";
        if (std::fabs(origProc.Chance - curProc->Chance) > 0.001f) ossChance << " (Original: " << origProc.Chance << "%) [MODIFIED]";
        lines.push_back(ossChance.str());

        if (origProc.ProcsPerMinute > 0.0f || curProc->ProcsPerMinute > 0.0f)
        {
            std::ostringstream ossPpm;
            ossPpm << std::fixed << std::setprecision(2) << "    ProcsPerMinute: " << curProc->ProcsPerMinute;
            if (std::fabs(origProc.ProcsPerMinute - curProc->ProcsPerMinute) > 0.001f) ossPpm << " (Original: " << origProc.ProcsPerMinute << ") [MODIFIED]";
            lines.push_back(ossPpm.str());
        }
        lines.push_back("  " + FormatFieldLine("ProcCooldown (ICD)", GetSpellProcCooldownMs(&origProc), GetSpellProcCooldownMs(curProc), " ms"));
    }

    uint32 bonusId = 0;
    if (SpellBonusEntry const* curBonus = ResolveSpellBonusEntry(spellId, bonusId))
    {
        SpellBonusEntry origBonus = *curBonus;
        auto origBonusIt = _originalBonuses.find(bonusId);
        if (origBonusIt != _originalBonuses.end()) origBonus = origBonusIt->second;

        lines.push_back("  [Coefficients - spell_bonus_data #" + std::to_string(bonusId) + "]");
        lines.push_back("  " + FormatCoeffLine("SPCoeff.Direct", origBonus.direct_damage, curBonus->direct_damage));
        lines.push_back("  " + FormatCoeffLine("SPCoeff.Dot",    origBonus.dot_damage,    curBonus->dot_damage));
        lines.push_back("  " + FormatCoeffLine("APCoeff.Direct", origBonus.ap_bonus,      curBonus->ap_bonus));
        lines.push_back("  " + FormatCoeffLine("APCoeff.Dot",    origBonus.ap_dot_bonus,  curBonus->ap_dot_bonus));
    }
    else
        lines.push_back("  [Coefficients]: Default WotLK formula (no spell_bonus_data row)");

    auto hookIt = _playerOnlyRules.find(spellId);
    if (hookIt != _playerOnlyRules.end())
    {
        lines.push_back("  [PlayersOnly Hooks Active]");
        if (!hookIt->second.directDamageOps.empty()) lines.push_back("    DirectDamageMod: " + FormatMathOps(hookIt->second.directDamageOps));
        if (!hookIt->second.dotDamageOps.empty())    lines.push_back("    DotDamageMod:    " + FormatMathOps(hookIt->second.dotDamageOps));
        if (!hookIt->second.healOps.empty())         lines.push_back("    HealMod:         " + FormatMathOps(hookIt->second.healOps));
        if (!hookIt->second.durationOps.empty())     lines.push_back("    Duration:        " + FormatMathOps(hookIt->second.durationOps));
        if (hookIt->second.extraCasts > 0)           lines.push_back("    ExtraCasts:      +" + std::to_string(hookIt->second.extraCasts));
        auto fmtD = [](std::string const& l, double v) { std::ostringstream o; o << "    " << l << ": " << std::showpos << std::fixed << std::setprecision(3) << v; return o.str(); };
        if (std::fabs(hookIt->second.extraSpDirect) > 0.0001) lines.push_back(fmtD("Extra SPCoeff.Direct", hookIt->second.extraSpDirect));
        if (std::fabs(hookIt->second.extraSpDot) > 0.0001)    lines.push_back(fmtD("Extra SPCoeff.Dot", hookIt->second.extraSpDot));
        if (std::fabs(hookIt->second.extraApDirect) > 0.0001) lines.push_back(fmtD("Extra APCoeff.Direct", hookIt->second.extraApDirect));
        if (std::fabs(hookIt->second.extraApDot) > 0.0001)    lines.push_back(fmtD("Extra APCoeff.Dot", hookIt->second.extraApDot));
    }
    else
        lines.push_back("  [PlayersOnly Hooks]: None");

    auto npcIt = _npcCompensations.find(spellId);
    if (_protectNPCs && npcIt != _npcCompensations.end())
    {
        std::ostringstream oss;
        oss << std::fixed << std::setprecision(3)
            << "  [NPC Guard Active] Direct: x" << npcIt->second.directMultiplier
            << " | DoT: x" << npcIt->second.dotMultiplier << " | Heal: x" << npcIt->second.healMultiplier;
        lines.push_back(oss.str());
    }
    else
        lines.push_back("  [NPC Guard]: " + std::string(_protectNPCs ? "Enabled (No counter-scale needed)" : "Disabled"));

    lines.push_back("============================================================");
    return lines;
}

bool ClassBalancingMgr::ParseMathExpr(std::string const& expr, MathOp& outOp) const
{
    if (expr.size() < 2) return false;
    char op = expr[0];
    if (op != '+' && op != '-' && op != '*' && op != '/') return false;
    try
    {
        std::string numStr = expr.substr(1);
        std::replace(numStr.begin(), numStr.end(), ',', '.');
        outOp.op = op;
        outOp.operand = std::stod(numStr);
        return std::isfinite(outOp.operand);
    }
    catch (...) { return false; }
}

double ClassBalancingMgr::ComputeFloatMath(double baseValue, char op, double operand, bool allowNegative) const
{
    double result = baseValue;
    switch (op)
    {
        case '+': result += operand; break;
        case '-': result -= operand; break;
        case '*': result *= operand; break;
        case '/': if (operand != 0.0) result /= operand; break;
        default: return baseValue;
    }
    if (!allowNegative && result < 0.0) result = 0.0;
    return result;
}

template <typename T>
T ClassBalancingMgr::ComputeMath(T baseValue, char op, double operand, bool allowNegative) const
{
    double result = ComputeFloatMath(static_cast<double>(baseValue), op, operand, allowNegative);
    return static_cast<T>(std::llround(result));
}

bool ClassBalancingMgr::ApplyOperation(SpellInfo* spellInfo, std::string const& key, std::string const& expr)
{
    MathOp mathOp;
    if (!ParseMathExpr(expr, mathOp)) return false;

    char op = mathOp.op;
    double operand = mathOp.operand;

    if (key == "Effect0.BasePoints")      spellInfo->Effects[0].BasePoints = ComputeMath(spellInfo->Effects[0].BasePoints, op, operand, true);
    else if (key == "Effect1.BasePoints") spellInfo->Effects[1].BasePoints = ComputeMath(spellInfo->Effects[1].BasePoints, op, operand, true);
    else if (key == "Effect2.BasePoints") spellInfo->Effects[2].BasePoints = ComputeMath(spellInfo->Effects[2].BasePoints, op, operand, true);
    else if (key == "Effect0.Amplitude")  spellInfo->Effects[0].Amplitude  = ComputeMath(spellInfo->Effects[0].Amplitude, op, operand, false);
    else if (key == "Effect1.Amplitude")  spellInfo->Effects[1].Amplitude  = ComputeMath(spellInfo->Effects[1].Amplitude, op, operand, false);
    else if (key == "Effect2.Amplitude")  spellInfo->Effects[2].Amplitude  = ComputeMath(spellInfo->Effects[2].Amplitude, op, operand, false);
    else if (key == "Cooldown")           spellInfo->RecoveryTime          = ComputeMath(spellInfo->RecoveryTime, op, operand, false);
    else if (key == "CategoryCooldown")   spellInfo->CategoryRecoveryTime  = ComputeMath(spellInfo->CategoryRecoveryTime, op, operand, false);
    else if (key == "ManaCost")           spellInfo->ManaCost              = ComputeMath(spellInfo->ManaCost, op, operand, false);
    else if (key == "ManaCostPct")        spellInfo->ManaCostPercentage    = ComputeMath(spellInfo->ManaCostPercentage, op, operand, false);
    else if (key == "ProcChance")
    {
        spellInfo->ProcChance = ComputeMath(spellInfo->ProcChance, op, operand, false);
        if (SpellProcEntry const* constProc = GetSpellProcEntrySafe(spellInfo))
        {
            BackupSpellProc(spellInfo->Id, constProc);
            SpellProcEntry* mutableProc = const_cast<SpellProcEntry*>(constProc);
            mutableProc->Chance = (mutableProc->Chance > 0.0f)
                ? static_cast<float>(ComputeFloatMath(static_cast<double>(mutableProc->Chance), op, operand, false))
                : static_cast<float>(spellInfo->ProcChance);
        }
    }
    else if (key == "ProcsPerMinute")
    {
        if (SpellProcEntry const* constProc = GetSpellProcEntrySafe(spellInfo))
        {
            BackupSpellProc(spellInfo->Id, constProc);
            SpellProcEntry* mutableProc = const_cast<SpellProcEntry*>(constProc);
            mutableProc->ProcsPerMinute = static_cast<float>(ComputeFloatMath(static_cast<double>(mutableProc->ProcsPerMinute), op, operand, false));
        }
        else return false;
    }
    else if (key == "ProcCooldown")
    {
        if (SpellProcEntry const* constProc = GetSpellProcEntrySafe(spellInfo))
        {
            BackupSpellProc(spellInfo->Id, constProc);
            SpellProcEntry* mutableProc = const_cast<SpellProcEntry*>(constProc);
            AssignProcCooldownMs(mutableProc->Cooldown, ComputeMath(ExtractProcCooldownMs(mutableProc->Cooldown), op, operand, false));
        }
        else return false;
    }
    else if (key == "StackAmount")
        spellInfo->StackAmount = ComputeMath(spellInfo->StackAmount, op, operand, false);
    else
        return false;

    if (_debugLog)
        LOG_INFO("module", ">> [ClassBalancing] Spell {} ({}): {} -> {}", spellInfo->Id, spellInfo->SpellName[0], key, expr);
    return true;
}

void ClassBalancingMgr::ApplyMeleeDamageHooks(Unit* attacker, uint32& damage) const
{
    if (!attacker || damage == 0 || !_hasAnyClassMult.load(std::memory_order_acquire))
        return;

    uint8 cls = GetOwningPlayerClass(attacker);
    if (cls == 0 || cls >= 12)
        return;

    std::shared_lock<std::shared_mutex> lock(_lock);
    if (!_enabled)
        return;

    double mult = _classMults[cls].Melee;
    if (std::fabs(mult - 1.0) > 0.0001)
        damage = static_cast<uint32>(std::max<int64>(1, std::llround(static_cast<double>(damage) * mult)));
}

void ClassBalancingMgr::ApplyDirectDamageHooks(Unit* attacker, int32& damage, SpellInfo const* spellInfo) const
{
    if (!attacker || !spellInfo || damage <= 0)
        return;

    std::shared_lock<std::shared_mutex> lock(_lock);
    if (!_enabled)
        return;

    if (IsPlayerOrPlayerOwned(attacker))
    {
        auto it = _playerOnlyRules.find(spellInfo->Id);
        if (it != _playerOnlyRules.end())
        {
            PlayerOnlyRule const& rule = it->second;
            double extraBonus = 0.0;
            if (std::fabs(rule.extraSpDirect) > 0.0001)
                extraBonus += rule.extraSpDirect * static_cast<double>(attacker->SpellBaseDamageBonusDone(spellInfo->GetSchoolMask()));
            if (std::fabs(rule.extraApDirect) > 0.0001)
            {
                WeaponAttackType attType = (spellInfo->DmgClass == SPELL_DAMAGE_CLASS_RANGED) ? RANGED_ATTACK : BASE_ATTACK;
                extraBonus += rule.extraApDirect * static_cast<double>(attacker->GetTotalAttackPowerValue(attType));
            }
            if (extraBonus != 0.0)
                damage = std::max<int32>(0, damage + static_cast<int32>(std::llround(extraBonus)));

            for (MathOp const& mathOp : rule.directDamageOps)
                damage = ComputeMath(damage, mathOp.op, mathOp.operand, false);
        }

        if (_hasAnyClassMult.load(std::memory_order_acquire))
        {
            uint8 cls = GetOwningPlayerClass(attacker);
            if (cls > 0 && cls < 12 && std::fabs(_classMults[cls].Direct - 1.0) > 0.0001)
                damage = std::max<int32>(0, static_cast<int32>(std::llround(static_cast<double>(damage) * _classMults[cls].Direct)));
        }
    }
    else if (_protectNPCs)
    {
        auto it = _npcCompensations.find(spellInfo->Id);
        if (it != _npcCompensations.end() && it->second.directMultiplier != 1.0)
            damage = static_cast<int32>(std::llround(static_cast<double>(damage) * it->second.directMultiplier));
    }
}

void ClassBalancingMgr::ApplyDotDamageHooks(Unit* attacker, uint32& damage, SpellInfo const* spellInfo) const
{
    if (!attacker || !spellInfo || damage == 0)
        return;

    std::shared_lock<std::shared_mutex> lock(_lock);
    if (!_enabled)
        return;

    if (IsPlayerOrPlayerOwned(attacker))
    {
        auto it = _playerOnlyRules.find(spellInfo->Id);
        if (it != _playerOnlyRules.end())
        {
            PlayerOnlyRule const& rule = it->second;
            double extraBonus = 0.0;
            if (std::fabs(rule.extraSpDot) > 0.0001)
                extraBonus += rule.extraSpDot * static_cast<double>(attacker->SpellBaseDamageBonusDone(spellInfo->GetSchoolMask()));
            if (std::fabs(rule.extraApDot) > 0.0001)
            {
                WeaponAttackType attType = (spellInfo->DmgClass == SPELL_DAMAGE_CLASS_RANGED) ? RANGED_ATTACK : BASE_ATTACK;
                extraBonus += rule.extraApDot * static_cast<double>(attacker->GetTotalAttackPowerValue(attType));
            }
            if (extraBonus != 0.0)
                damage = static_cast<uint32>(std::llround(std::max(0.0, static_cast<double>(damage) + extraBonus)));

            for (MathOp const& mathOp : rule.dotDamageOps)
                damage = ComputeMath(damage, mathOp.op, mathOp.operand, false);
        }

        if (_hasAnyClassMult.load(std::memory_order_acquire))
        {
            uint8 cls = GetOwningPlayerClass(attacker);
            if (cls > 0 && cls < 12 && std::fabs(_classMults[cls].Dot - 1.0) > 0.0001)
                damage = static_cast<uint32>(std::max<int64>(1, std::llround(static_cast<double>(damage) * _classMults[cls].Dot)));
        }
    }
    else if (_protectNPCs)
    {
        auto it = _npcCompensations.find(spellInfo->Id);
        if (it != _npcCompensations.end() && it->second.dotMultiplier != 1.0)
            damage = static_cast<uint32>(std::llround(static_cast<double>(damage) * it->second.dotMultiplier));
    }
}

void ClassBalancingMgr::ApplyHealHooks(Unit* healer, uint32& heal, SpellInfo const* spellInfo) const
{
    if (!healer || !spellInfo || heal == 0)
        return;

    std::shared_lock<std::shared_mutex> lock(_lock);
    if (!_enabled)
        return;

    if (IsPlayerOrPlayerOwned(healer))
    {
        auto it = _playerOnlyRules.find(spellInfo->Id);
        if (it != _playerOnlyRules.end())
        {
            PlayerOnlyRule const& rule = it->second;
            double extraBonus = 0.0;
            bool isHotOnly = HasHotEffect(spellInfo) && !HasDirectHealEffect(spellInfo);
            double spDelta = isHotOnly ? rule.extraSpDot : rule.extraSpDirect;
            double apDelta = isHotOnly ? rule.extraApDot : rule.extraApDirect;

            if (std::fabs(spDelta) > 0.0001)
                extraBonus += spDelta * static_cast<double>(healer->SpellBaseHealingBonusDone(spellInfo->GetSchoolMask()));
            if (std::fabs(apDelta) > 0.0001)
                extraBonus += apDelta * static_cast<double>(healer->GetTotalAttackPowerValue(BASE_ATTACK));
            if (extraBonus != 0.0)
                heal = static_cast<uint32>(std::llround(std::max(0.0, static_cast<double>(heal) + extraBonus)));

            for (MathOp const& mathOp : rule.healOps)
                heal = ComputeMath(heal, mathOp.op, mathOp.operand, false);
        }

        if (_hasAnyClassMult.load(std::memory_order_acquire))
        {
            uint8 cls = GetOwningPlayerClass(healer);
            if (cls > 0 && cls < 12 && std::fabs(_classMults[cls].Heal - 1.0) > 0.0001)
                heal = static_cast<uint32>(std::max<int64>(1, std::llround(static_cast<double>(heal) * _classMults[cls].Heal)));
        }
    }
    else if (_protectNPCs)
    {
        auto it = _npcCompensations.find(spellInfo->Id);
        if (it != _npcCompensations.end() && it->second.healMultiplier != 1.0)
            heal = static_cast<uint32>(std::llround(static_cast<double>(heal) * it->second.healMultiplier));
    }
}

void ClassBalancingMgr::ApplyExtraCastsHook(Spell* spell, Unit* caster, SpellInfo const* spellInfo) const
{
    if (s_extraCastDepth > 0 || !caster || !spellInfo || !IsPlayerOrPlayerOwned(caster))
        return;

    uint32 count = 0;
    {
        std::shared_lock<std::shared_mutex> lock(_lock);
        if (!_enabled) return;
        auto it = _playerOnlyRules.find(spellInfo->Id);
        if (it == _playerOnlyRules.end() || it->second.extraCasts == 0) return;
        count = std::min<uint32>(MAX_EXTRA_CASTS, it->second.extraCasts);
    }

    Unit* target = spell ? spell->m_targets.GetUnitTarget() : nullptr;
    if (!target)
        target = spellInfo->IsPositive() ? caster : caster->GetVictim();

    if (!target || !target->IsAlive() || !caster->IsAlive())
        return;

    ExtraCastGuard guard(s_extraCastDepth);
    for (uint32 i = 0; i < count; ++i)
    {
        if (!caster->IsAlive() || !target->IsAlive())
            break;
        caster->CastSpell(target, spellInfo->Id, true);
    }
}

void ClassBalancingMgr::ApplyCooldownResetHook(Unit* caster, SpellInfo const* spellInfo) const
{
    if (s_extraCastDepth > 0 || !caster || !spellInfo)
        return;

    bool shouldReset = false;
    {
        std::shared_lock<std::shared_mutex> lock(_lock);
        shouldReset = _enabled && (_zeroCooldownSpellIds.count(spellInfo->Id) > 0);
    }
    if (!shouldReset) return;

    Player* player = caster->ToPlayer();
    if (!player || !player->GetSession()) return;

    player->m_Events.AddEventAtOffset(new ClearClientCooldownEvent(player->GetGUID(), spellInfo->Id), std::chrono::milliseconds(50));
}

void ClassBalancingMgr::ApplyDurationHook(Aura const* aura, int32& maxDuration) const
{
    if (!aura || maxDuration <= 0)
        return;

    Unit* caster = aura->GetCaster();
    if (!IsPlayerOrPlayerOwned(caster))
        return;

    std::shared_lock<std::shared_mutex> lock(_lock);
    if (!_enabled) return;

    auto it = _playerOnlyRules.find(aura->GetId());
    if (it == _playerOnlyRules.end() || it->second.durationOps.empty())
        return;

    for (MathOp const& mathOp : it->second.durationOps)
        maxDuration = ComputeMath(maxDuration, mathOp.op, mathOp.operand, false);
}

class ClassBalancingWorldScript : public WorldScript
{
public:
    ClassBalancingWorldScript() : WorldScript("ClassBalancingWorldScript") { }

    void OnStartup() override { sClassBalancingMgr->LoadConfig(true); }
    void OnAfterConfigLoad(bool reload) override { if (reload) sClassBalancingMgr->LoadConfig(true); }
};

class ClassBalancingUnitScript : public UnitScript
{
public:
    ClassBalancingUnitScript() : UnitScript("ClassBalancingUnitScript") { }

    void ModifyMeleeDamage(Unit* /*target*/, Unit* attacker, uint32& damage) override
    {
        sClassBalancingMgr->ApplyMeleeDamageHooks(attacker, damage);
    }

    void ModifySpellDamageTaken(Unit* /*target*/, Unit* attacker, int32& damage, SpellInfo const* spellInfo) override
    {
        sClassBalancingMgr->ApplyDirectDamageHooks(attacker, damage, spellInfo);
    }

    void ModifyPeriodicDamageAurasTick(Unit* /*target*/, Unit* attacker, uint32& damage, SpellInfo const* spellInfo) override
    {
        sClassBalancingMgr->ApplyDotDamageHooks(attacker, damage, spellInfo);
    }

    void ModifyHealReceived(Unit* /*target*/, Unit* healer, uint32& heal, SpellInfo const* spellInfo) override
    {
        sClassBalancingMgr->ApplyHealHooks(healer, heal, spellInfo);
    }
};

class ClassBalancingSpellScript : public SpellSC
{
public:
    ClassBalancingSpellScript() : SpellSC("ClassBalancingSpellScript") { }

    void OnSpellCast(Spell* spell, Unit* caster, SpellInfo const* spellInfo, bool /*skipCheck*/) override
    {
        sClassBalancingMgr->ApplyExtraCastsHook(spell, caster, spellInfo);
        sClassBalancingMgr->ApplyCooldownResetHook(caster, spellInfo);
    }

    void OnCalcMaxDuration(Aura const* aura, int32& maxDuration) override
    {
        sClassBalancingMgr->ApplyDurationHook(aura, maxDuration);
    }
};

class ClassBalancingPlayerScript : public PlayerScript
{
public:
    ClassBalancingPlayerScript() : PlayerScript("ClassBalancingPlayerScript") { }

    void OnPlayerLogout(Player* player) override
    {
        if (player)
            sClassBalancingMgr->UnregisterAddonSubscriber(player->GetGUID());
    }
};

void AddClassBalancingCoreScripts()
{
    new ClassBalancingWorldScript();
    new ClassBalancingUnitScript();
    new ClassBalancingSpellScript();
    new ClassBalancingPlayerScript();
}
