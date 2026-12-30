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
#include <algorithm>
#include <cctype>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iomanip>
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

    // Supports both AzerothCore GetSpellProcEntry(uint32) and GetSpellProcEntry(SpellInfo const*)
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

    // Supports both Milliseconds (std::chrono::milliseconds) and integral Cooldown in SpellProcEntry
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

    // True for Players, Playerbots, and Player-owned Pets/Totems/Guardians.
    // False for all World/Dungeon/Raid NPCs and bosses (and players mind-controlled by an NPC).
    bool IsPlayerOrPlayerOwned(Unit* unit)
    {
        if (!unit)
            return false;

        return unit->GetCharmerOrOwnerPlayerOrPlayerItself() != nullptr;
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
        if (!spellInfo)
            return false;
        for (uint8 i = 0; i < MAX_SPELL_EFFECTS; ++i)
        {
            if (spellInfo->Effects[i].Effect == SPELL_EFFECT_HEAL ||
                spellInfo->Effects[i].Effect == SPELL_EFFECT_HEAL_MAX_HEALTH ||
                spellInfo->Effects[i].Effect == SPELL_EFFECT_HEAL_PCT)
                return true;
        }
        return false;
    }

    bool HasHotEffect(SpellInfo const* spellInfo)
    {
        if (!spellInfo)
            return false;
        for (uint8 i = 0; i < MAX_SPELL_EFFECTS; ++i)
        {
            if (spellInfo->Effects[i].Effect == SPELL_EFFECT_APPLY_AURA &&
                spellInfo->Effects[i].ApplyAuraName == SPELL_AURA_PERIODIC_HEAL)
                return true;
        }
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

    // Standard WotLK 3.3.5a default Spell Power coefficient estimation (used when spell_bonus_data has no explicit override)
    double EstimateDefaultSpCoeff(SpellInfo const* spellInfo, bool isDot)
    {
        if (!spellInfo)
            return 0.0;

        if (isDot)
        {
            int32 duration = spellInfo->GetMaxDuration();
            if (duration <= 0)
                return 0.0;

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

            if (amplitude == 0)
                return 0.0;

            double ticks = std::max(1.0, static_cast<double>(duration) / static_cast<double>(amplitude));
            double clampedDur = std::clamp(static_cast<double>(duration), 3000.0, 15000.0);
            double totalCoeff = clampedDur / 15000.0;
            if (HasHotEffect(spellInfo))
                totalCoeff *= 1.88;
            return totalCoeff / ticks;
        }

        int32 castTime = spellInfo->CastTimeEntry ? spellInfo->CastTimeEntry->CastTime : 0;
        double clampedCast = std::clamp(static_cast<double>(castTime), 1500.0, 3500.0);
        double coeff = clampedCast / 3500.0;
        if (HasDirectHealEffect(spellInfo))
            coeff *= 1.88;
        return coeff;
    }

    std::string FormatMathOps(std::vector<MathOp> const& ops)
    {
        std::ostringstream oss;
        for (size_t i = 0; i < ops.size(); ++i)
        {
            if (i > 0)
                oss << ", ";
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
        if (showPlus)
            oss << std::showpos;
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
            default:
                break;
        }
        return "Effect " + std::to_string(index + 1);
    }

    template <typename T>
    std::string FormatFieldLine(std::string const& label, T origVal, T curVal, std::string const& unitSuffix = "")
    {
        std::ostringstream oss;
        oss << "  " << label << ": " << curVal << unitSuffix;
        if (origVal != curVal)
            oss << " (Original: " << origVal << unitSuffix << ") [MODIFIED]";
        return oss.str();
    }

    std::string FormatCoeffLine(std::string const& label, float origVal, float curVal)
    {
        std::ostringstream oss;
        oss << std::fixed << std::setprecision(3);
        oss << "  " << label << ": ";
        if (curVal < 0.0f)
            oss << "Default WotLK (-1)";
        else
            oss << curVal;

        if (std::fabs(origVal - curVal) > 0.0001f)
            oss << " (Original: " << origVal << ") [MODIFIED]";
        return oss.str();
    }
}

ClassBalancingMgr* ClassBalancingMgr::instance()
{
    static ClassBalancingMgr instance;
    return &instance;
}

SpellProcEntry const* ClassBalancingMgr::GetSpellProcEntrySafe(SpellInfo const* spellInfo)
{
    if (!spellInfo)
        return nullptr;

    return GetProcEntryCompat(sSpellMgr, spellInfo, 0);
}

int64 ClassBalancingMgr::GetSpellProcCooldownMs(SpellProcEntry const* entry)
{
    if (!entry)
        return 0;

    return ExtractProcCooldownMs(entry->Cooldown);
}

void ClassBalancingMgr::LoadConfig(bool reloadFromConf)
{
    if (reloadFromConf)
    {
        _enabled = sConfigMgr->GetOption<bool>("ClassBalancing.Enable", true);
        _configDir = sConfigMgr->GetOption<std::string>("ClassBalancing.ConfigDir", "configs/modules/class_balancing");
        _protectNPCs = sConfigMgr->GetOption<bool>("ClassBalancing.ProtectNPCs", true);
        _forcePlayersOnly = sConfigMgr->GetOption<bool>("ClassBalancing.ForcePlayersOnly", false);
        _debugLog = sConfigMgr->GetOption<bool>("ClassBalancing.DebugLog", false);

        std::string confProfile = Trim(sConfigMgr->GetOption<std::string>("ClassBalancing.ActiveProfile", ""));
        std::string lowerProfile = ToLower(confProfile);
        if (lowerProfile == "none" || lowerProfile == "off")
            _activeProfile.clear();
        else
            _activeProfile = confProfile;
    }

    // Always restore original 3.3.5a values and clear hooks first
    RestoreAll();

    if (!_enabled)
    {
        LOG_INFO("module", ">> [ClassBalancing] Disabled via config. All spells, procs and coefficients restored to 3.3.5a defaults.");
        BroadcastAddonSync();
        return;
    }

    _patchedFieldsCount = 0;
    ApplyAllFromDirectory(_configDir);
    RebuildAddonTooltipCache();
    BroadcastAddonSync();

    LOG_INFO("module", ">> [ClassBalancing] Loaded {} modifications ({} RAM-patched spells, {} RAM-patched procs, {} RAM-patched bonus entries, {} PlayersOnly rules, {} NPC-guarded spells, active profile: '{}') from '{}'.",
        _patchedFieldsCount, _originals.size(), _originalProcs.size(), _originalBonuses.size(), _playerOnlyRules.size(), _npcCompensations.size(),
        _activeProfile.empty() ? "none" : _activeProfile, _configDir);
}

std::vector<std::string> ClassBalancingMgr::GetAvailableProfiles() const
{
    std::set<std::string> found;
    fs::path profilesDir = fs::path(_configDir) / "profiles";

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
        _activeProfile.clear();
        LoadConfig(false);
        outMessage = "[ClassBalancing] Active profile cleared (none). Reloaded base .ini files.";
        return true;
    }

    // Prevent path traversal
    if (trimmed.find("..") != std::string::npos ||
        trimmed.find('/') != std::string::npos ||
        trimmed.find('\\') != std::string::npos)
    {
        outMessage = "[ClassBalancing] Invalid profile name.";
        return false;
    }

    fs::path profilesDir = fs::path(_configDir) / "profiles";
    fs::path profileFile = profilesDir / (trimmed + ".ini");
    fs::path profileFolder = profilesDir / trimmed;

    bool existsAsFile = fs::exists(profileFile) && fs::is_regular_file(profileFile);
    bool existsAsFolder = fs::exists(profileFolder) && fs::is_directory(profileFolder);

    if (!existsAsFile && !existsAsFolder)
    {
        outMessage = "[ClassBalancing] Profile '" + trimmed + "' not found in '" + profilesDir.string() + "'.";
        return false;
    }

    _activeProfile = trimmed;
    LoadConfig(false);
    outMessage = "[ClassBalancing] Switched active profile to '" + _activeProfile + "' and reloaded (" + std::to_string(_patchedFieldsCount) + " modifications active).";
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
        {
            if (SpellProcEntry const* entry = GetSpellProcEntrySafe(spellInfo))
                *const_cast<SpellProcEntry*>(entry) = origProc;
        }
    }
}

void ClassBalancingMgr::ApplyAllFromDirectory(std::string const& rootDir)
{
    fs::path rootPath(rootDir);
    if (!fs::exists(rootPath) || !fs::is_directory(rootPath))
    {
        LOG_WARN("module", ">> [ClassBalancing] Config directory '{}' not found. Use '.cb export' to generate it.", rootDir);
        return;
    }

    // 1. Load all regular .ini files outside the profiles/ subfolder
    for (auto const& entry : fs::recursive_directory_iterator(rootPath))
    {
        if (!entry.is_regular_file() || entry.path().extension() != ".ini")
            continue;

        fs::path relPath = fs::relative(entry.path(), rootPath);
        if (!relPath.empty() && ToLower(relPath.begin()->string()) == "profiles")
            continue;

        ParseIniFile(entry.path().string());
    }

    // 2. Load only the active profile from profiles/ (if any)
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
            {
                if (entry.is_regular_file() && entry.path().extension() == ".ini")
                    ParseIniFile(entry.path().string());
            }
            loadedAny = true;
        }

        if (!loadedAny)
            LOG_WARN("module", ">> [ClassBalancing] Configured ActiveProfile '{}' was not found in '{}'.", _activeProfile, profilesDir.string());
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

        // Section header: [SpellID]
        if (line.front() == '[' && line.back() == ']')
        {
            if (currentSpellId != 0 && !currentEntries.empty())
                ProcessSpellBlock(currentSpellId, currentEntries, filePath);

            currentEntries.clear();
            std::string idStr = Trim(line.substr(1, line.size() - 2));
            try
            {
                currentSpellId = static_cast<uint32>(std::stoul(idStr));
            }
            catch (...)
            {
                currentSpellId = 0;
            }
            continue;
        }

        if (currentSpellId == 0)
            continue;

        size_t eqPos = line.find('=');
        if (eqPos == std::string::npos)
            continue;

        std::string key = Trim(line.substr(0, eqPos));
        std::string expr = Trim(line.substr(eqPos + 1));
        currentEntries.emplace_back(key, expr);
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
        if (key == "PlayersOnly")
            continue;

        MathOp mathOp;
        if (!ParseMathExpr(expr, mathOp))
            continue;

        // Spell Power / Attack Power Coefficients (RAM spell_bonus_data + Player-only fallback)
        if (IsCoefficientKey(key))
        {
            if (ApplyCoefficientOperation(constSpell, key, mathOp, explicitPlayersOnly || _forcePlayersOnly))
            {
                ++_patchedFieldsCount;
                touchedAny = true;
            }
            continue;
        }

        // Explicit hook keys (always Player/Bot/Pet only, never touch NPCs)
        if (key == "DamageMod")
        {
            _playerOnlyRules[spellId].directDamageOps.push_back(mathOp);
            _playerOnlyRules[spellId].dotDamageOps.push_back(mathOp);
            ++_patchedFieldsCount;
            touchedAny = true;
            continue;
        }
        if (key == "DirectDamageMod")
        {
            _playerOnlyRules[spellId].directDamageOps.push_back(mathOp);
            ++_patchedFieldsCount;
            touchedAny = true;
            continue;
        }
        if (key == "DotDamageMod")
        {
            _playerOnlyRules[spellId].dotDamageOps.push_back(mathOp);
            ++_patchedFieldsCount;
            touchedAny = true;
            continue;
        }
        if (key == "HealMod")
        {
            _playerOnlyRules[spellId].healOps.push_back(mathOp);
            ++_patchedFieldsCount;
            touchedAny = true;
            continue;
        }
        if (key == "Duration")
        {
            _playerOnlyRules[spellId].durationOps.push_back(mathOp);
            ++_patchedFieldsCount;
            touchedAny = true;
            continue;
        }
        if (key == "ExtraCasts")
        {
            PlayerOnlyRule& rule = _playerOnlyRules[spellId];
            uint32 updated = ComputeMath<uint32>(rule.extraCasts, mathOp.op, mathOp.operand, false);
            rule.extraCasts = std::min<uint32>(MAX_EXTRA_CASTS, updated);
            ++_patchedFieldsCount;
            touchedAny = true;
            continue;
        }

        // Route BasePoints to Player-only hooks if PlayersOnly=true or ForcePlayersOnly=1
        int8 effIdx = GetBasePointsEffectIndex(key);
        if (effIdx != -1 && (explicitPlayersOnly || _forcePlayersOnly))
        {
            SpellEffectInfo const& eff = constSpell->Effects[effIdx];
            if (IsDirectDamageEffect(eff))
            {
                _playerOnlyRules[spellId].directDamageOps.push_back(mathOp);
                ++_patchedFieldsCount;
                touchedAny = true;
                continue;
            }
            if (IsDotEffect(eff))
            {
                _playerOnlyRules[spellId].dotDamageOps.push_back(mathOp);
                ++_patchedFieldsCount;
                touchedAny = true;
                continue;
            }
            if (IsHealEffect(eff))
            {
                _playerOnlyRules[spellId].healOps.push_back(mathOp);
                ++_patchedFieldsCount;
                touchedAny = true;
                continue;
            }
        }

        // If explicit PlayersOnly = true, never patch shared SpellInfo fields in RAM
        if (explicitPlayersOnly)
            continue;

        // Standard RAM-only SpellInfo / SpellProc patching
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
            bool cdZeroed = (orig.RecoveryTime > 0 && constSpell->RecoveryTime == 0) ||
                            (orig.CategoryRecoveryTime > 0 && constSpell->CategoryRecoveryTime == 0);
            if (cdZeroed)
                _zeroCooldownSpellIds.insert(spellId);
        }
    }

    // Build automatic NPC counter-scaling guard for any RAM-patched Damage/DoT/Heal BasePoints
    if (ramPatchedAny && _protectNPCs)
        BuildNpcCompensation(spellId, constSpell);
}

void ClassBalancingMgr::RebuildAddonTooltipCache()
{
    _addonTooltipLines.clear();

    for (uint32 spellId : _touchedSpellIds)
    {
        SpellInfo const* spell = sSpellMgr->GetSpellInfo(spellId);
        if (!spell)
            continue;

        std::vector<std::string> lines;

        auto origIt = _originals.find(spellId);
        if (origIt != _originals.end())
        {
            OriginalSpellData const& orig = origIt->second;

            for (uint8 i = 0; i < MAX_SPELL_EFFECTS; ++i)
            {
                if (!spell->Effects[i].IsEffect())
                    continue;

                if (spell->Effects[i].BasePoints != orig.BasePoints[i])
                {
                    std::string label = GetShortEffectLabel(spell->Effects[i], i);
                    lines.push_back(label + ": " + std::to_string(spell->Effects[i].BasePoints) +
                                    " (Orig: " + std::to_string(orig.BasePoints[i]) + ")");
                }

                if (spell->Effects[i].Amplitude != orig.Amplitude[i])
                {
                    lines.push_back("Tick Interval: " + FormatSeconds(spell->Effects[i].Amplitude) +
                                    " (Orig: " + FormatSeconds(orig.Amplitude[i]) + ")");
                }
            }

            if (spell->RecoveryTime != orig.RecoveryTime)
                lines.push_back("Cooldown: " + FormatSeconds(spell->RecoveryTime) +
                                " (Orig: " + FormatSeconds(orig.RecoveryTime) + ")");

            if (spell->CategoryRecoveryTime != orig.CategoryRecoveryTime)
                lines.push_back("Category CD: " + FormatSeconds(spell->CategoryRecoveryTime) +
                                " (Orig: " + FormatSeconds(orig.CategoryRecoveryTime) + ")");

            if (spell->ManaCost != orig.ManaCost)
                lines.push_back("Cost: " + std::to_string(spell->ManaCost) +
                                " (Orig: " + std::to_string(orig.ManaCost) + ")");

            if (spell->ManaCostPercentage != orig.ManaCostPercentage)
                lines.push_back("Mana Cost: " + std::to_string(spell->ManaCostPercentage) +
                                "% (Orig: " + std::to_string(orig.ManaCostPercentage) + "%)");

            if (spell->StackAmount != orig.StackAmount)
                lines.push_back("Max Stacks: " + std::to_string(spell->StackAmount) +
                                " (Orig: " + std::to_string(orig.StackAmount) + ")");
        }

        // SpellProcEntry changes (Chance / PPM / ICD)
        bool reportedProcChance = false;
        auto origProcIt = _originalProcs.find(spellId);
        if (origProcIt != _originalProcs.end())
        {
            if (SpellProcEntry const* curProc = GetSpellProcEntrySafe(spell))
            {
                SpellProcEntry const& origProc = origProcIt->second;

                if (std::fabs(curProc->Chance - origProc.Chance) > 0.001f)
                {
                    lines.push_back("Proc Chance: " + FormatFloatVal(curProc->Chance, 1) +
                                    "% (Orig: " + FormatFloatVal(origProc.Chance, 1) + "%)");
                    reportedProcChance = true;
                }

                if (std::fabs(curProc->ProcsPerMinute - origProc.ProcsPerMinute) > 0.001f)
                    lines.push_back("PPM: " + FormatFloatVal(curProc->ProcsPerMinute, 2) +
                                    " (Orig: " + FormatFloatVal(origProc.ProcsPerMinute, 2) + ")");

                int64 origIcd = GetSpellProcCooldownMs(&origProc);
                int64 curIcd = GetSpellProcCooldownMs(curProc);
                if (curIcd != origIcd)
                    lines.push_back("Internal CD: " + FormatSeconds(curIcd) +
                                    " (Orig: " + FormatSeconds(origIcd) + ")");
            }
        }

        if (!reportedProcChance && origIt != _originals.end() && spell->ProcChance != origIt->second.ProcChance)
            lines.push_back("Proc Chance: " + std::to_string(spell->ProcChance) +
                            "% (Orig: " + std::to_string(origIt->second.ProcChance) + "%)");

        // RAM-patched spell_bonus_data coefficients
        uint32 bonusId = 0;
        if (SpellBonusEntry const* curBonus = ResolveSpellBonusEntry(spellId, bonusId))
        {
            auto origBonusIt = _originalBonuses.find(bonusId);
            if (origBonusIt != _originalBonuses.end())
            {
                SpellBonusEntry const& origBonus = origBonusIt->second;
                if (std::fabs(curBonus->direct_damage - origBonus.direct_damage) > 0.0001f)
                    lines.push_back("SP Coeff (Direct): " + FormatFloatVal(curBonus->direct_damage, 3) +
                                    " (Orig: " + FormatFloatVal(origBonus.direct_damage, 3) + ")");
                if (std::fabs(curBonus->dot_damage - origBonus.dot_damage) > 0.0001f)
                    lines.push_back("SP Coeff (DoT): " + FormatFloatVal(curBonus->dot_damage, 3) +
                                    " (Orig: " + FormatFloatVal(origBonus.dot_damage, 3) + ")");
                if (std::fabs(curBonus->ap_bonus - origBonus.ap_bonus) > 0.0001f)
                    lines.push_back("AP Coeff (Direct): " + FormatFloatVal(curBonus->ap_bonus, 3) +
                                    " (Orig: " + FormatFloatVal(origBonus.ap_bonus, 3) + ")");
                if (std::fabs(curBonus->ap_dot_bonus - origBonus.ap_dot_bonus) > 0.0001f)
                    lines.push_back("AP Coeff (DoT): " + FormatFloatVal(curBonus->ap_dot_bonus, 3) +
                                    " (Orig: " + FormatFloatVal(origBonus.ap_dot_bonus, 3) + ")");
            }
        }

        // Player-only hook overrides
        auto hookIt = _playerOnlyRules.find(spellId);
        if (hookIt != _playerOnlyRules.end())
        {
            PlayerOnlyRule const& rule = hookIt->second;
            if (!rule.directDamageOps.empty())
                lines.push_back("Direct Damage: " + FormatMathOps(rule.directDamageOps) + " (Players)");
            if (!rule.dotDamageOps.empty())
                lines.push_back("DoT Damage: " + FormatMathOps(rule.dotDamageOps) + " (Players)");
            if (!rule.healOps.empty())
                lines.push_back("Healing: " + FormatMathOps(rule.healOps) + " (Players)");
            if (!rule.durationOps.empty())
                lines.push_back("Duration: " + FormatMathOps(rule.durationOps) + " (Players)");
            if (rule.extraCasts > 0)
                lines.push_back("Extra Casts/Hits: +" + std::to_string(rule.extraCasts) + " (Players)");
            if (std::fabs(rule.extraSpDirect) > 0.0001)
                lines.push_back("SP Coeff (Direct): " + FormatFloatVal(rule.extraSpDirect, 3, true));
            if (std::fabs(rule.extraSpDot) > 0.0001)
                lines.push_back("SP Coeff (DoT): " + FormatFloatVal(rule.extraSpDot, 3, true));
            if (std::fabs(rule.extraApDirect) > 0.0001)
                lines.push_back("AP Coeff (Direct): " + FormatFloatVal(rule.extraApDirect, 3, true));
            if (std::fabs(rule.extraApDot) > 0.0001)
                lines.push_back("AP Coeff (DoT): " + FormatFloatVal(rule.extraApDot, 3, true));
        }

        if (!lines.empty())
            _addonTooltipLines[spellId] = std::move(lines);
    }
}

void ClassBalancingMgr::RegisterAddonSubscriber(Player* player)
{
    if (!player)
        return;

    _addonSubscribers.insert(player->GetGUID());
    SendAddonSyncToPlayer(player);
}

void ClassBalancingMgr::SendAddonPacket(Player* player, std::string const& payload) const
{
    if (!player || !player->GetSession())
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

void ClassBalancingMgr::SendAddonSyncToPlayer(Player* player) const
{
    if (!player || !player->GetSession())
        return;

    SendAddonPacket(player, "CLEAR");

    if (!_enabled || _addonTooltipLines.empty())
    {
        SendAddonPacket(player, "END|0");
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
                SendAddonPacket(player, batch);
                batch = "B|";
                hasBatchData = false;
            }

            if (hasBatchData)
                batch.push_back('^');
            batch += entry;
            hasBatchData = true;
        }
    }

    if (hasBatchData)
        SendAddonPacket(player, batch);

    SendAddonPacket(player, "END|" + std::to_string(_addonTooltipLines.size()));
}

void ClassBalancingMgr::BroadcastAddonSync()
{
    for (auto it = _addonSubscribers.begin(); it != _addonSubscribers.end(); )
    {
        if (Player* player = ObjectAccessor::FindPlayer(*it))
        {
            SendAddonSyncToPlayer(player);
            ++it;
        }
        else
        {
            it = _addonSubscribers.erase(it);
        }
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
    {
        if (float const* fp = getFieldPtr(const_cast<SpellBonusEntry*>(constBonus)))
            currentExplicitVal = *fp;
    }

    // Patch spell_bonus_data directly in RAM if an explicit entry (>= 0.0f) exists and not forced to PlayersOnly hook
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

    // Dynamic Player/Bot/Pet hook fallback (works on 100% of spells, even if missing from spell_bonus_data or PlayersOnly=true)
    bool isSp = (key == "SPCoeff.Direct" || key == "SPCoeff.Dot");
    bool isDot = (key == "SPCoeff.Dot" || key == "APCoeff.Dot");

    double delta = 0.0;
    if (mathOp.op == '+')
    {
        delta = mathOp.operand;
    }
    else if (mathOp.op == '-')
    {
        delta = -mathOp.operand;
    }
    else
    {
        double baseline = (currentExplicitVal >= 0.0f)
            ? static_cast<double>(currentExplicitVal)
            : (isSp ? EstimateDefaultSpCoeff(spellInfo, isDot) : 0.0);

        double newCoeff = ComputeFloatMath(baseline, mathOp.op, mathOp.operand, false);
        delta = newCoeff - baseline;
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
    if (it == _originals.end() || !patchedSpell)
        return;

    OriginalSpellData const& orig = it->second;
    NpcCompensation comp;
    bool needed = false;

    for (uint8 i = 0; i < MAX_SPELL_EFFECTS; ++i)
    {
        int32 origBp = orig.BasePoints[i];
        int32 newBp = patchedSpell->Effects[i].BasePoints;

        if (origBp <= 0 || newBp <= 0 || origBp == newBp)
            continue;

        double ratio = static_cast<double>(origBp) / static_cast<double>(newBp);
        SpellEffectInfo const& eff = patchedSpell->Effects[i];

        if (IsDirectDamageEffect(eff))
        {
            comp.directMultiplier = ratio;
            needed = true;
        }
        else if (IsDotEffect(eff))
        {
            comp.dotMultiplier = ratio;
            needed = true;
        }
        else if (IsHealEffect(eff))
        {
            comp.healMultiplier = ratio;
            needed = true;
        }
    }

    if (needed)
        _npcCompensations[spellId] = comp;
}

std::vector<std::string> ClassBalancingMgr::InspectSpell(uint32 spellId) const
{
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
    if (origIt != _originals.end())
    {
        orig = origIt->second;
    }
    else
    {
        for (uint8 i = 0; i < MAX_SPELL_EFFECTS; ++i)
        {
            orig.BasePoints[i] = spell->Effects[i].BasePoints;
            orig.Amplitude[i] = spell->Effects[i].Amplitude;
        }
        orig.RecoveryTime = spell->RecoveryTime;
        orig.CategoryRecoveryTime = spell->CategoryRecoveryTime;
        orig.ManaCost = spell->ManaCost;
        orig.ManaCostPercentage = spell->ManaCostPercentage;
        orig.ProcChance = spell->ProcChance;
        orig.StackAmount = spell->StackAmount;
    }

    lines.push_back("============================================================");
    lines.push_back("[ClassBalancing] Inspect [" + std::to_string(spellId) + "] " + name + rank +
                    " | Module: " + (_enabled ? "ON" : "OFF") +
                    " | Profile: " + (_activeProfile.empty() ? "none" : _activeProfile));
    lines.push_back("------------------------------------------------------------");

    for (uint8 i = 0; i < MAX_SPELL_EFFECTS; ++i)
    {
        if (!spell->Effects[i].IsEffect())
            continue;

        lines.push_back(FormatFieldLine("Effect" + std::to_string(i) + ".BasePoints",
            orig.BasePoints[i], spell->Effects[i].BasePoints));

        if (orig.Amplitude[i] > 0 || spell->Effects[i].Amplitude > 0)
            lines.push_back(FormatFieldLine("Effect" + std::to_string(i) + ".Amplitude",
                orig.Amplitude[i], spell->Effects[i].Amplitude, " ms"));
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

    // Active combat proc entry (SpellProcEntry in RAM)
    if (SpellProcEntry const* curProc = GetSpellProcEntrySafe(spell))
    {
        SpellProcEntry origProc = *curProc;
        auto origProcIt = _originalProcs.find(spellId);
        if (origProcIt != _originalProcs.end())
            origProc = origProcIt->second;

        lines.push_back("  [SpellProc RAM (Active Combat Roll)]");
        std::ostringstream ossChance;
        ossChance << std::fixed << std::setprecision(2) << "    Chance: " << curProc->Chance << "%";
        if (std::fabs(origProc.Chance - curProc->Chance) > 0.001f)
            ossChance << " (Original: " << origProc.Chance << "%) [MODIFIED]";
        lines.push_back(ossChance.str());

        if (origProc.ProcsPerMinute > 0.0f || curProc->ProcsPerMinute > 0.0f)
        {
            std::ostringstream ossPpm;
            ossPpm << std::fixed << std::setprecision(2) << "    ProcsPerMinute: " << curProc->ProcsPerMinute;
            if (std::fabs(origProc.ProcsPerMinute - curProc->ProcsPerMinute) > 0.001f)
                ossPpm << " (Original: " << origProc.ProcsPerMinute << ") [MODIFIED]";
            lines.push_back(ossPpm.str());
        }

        int64 origIcd = GetSpellProcCooldownMs(&origProc);
        int64 curIcd = GetSpellProcCooldownMs(curProc);
        lines.push_back("  " + FormatFieldLine("ProcCooldown (ICD)", origIcd, curIcd, " ms"));
    }

    // Spell Power / Attack Power Coefficients (spell_bonus_data)
    uint32 bonusId = 0;
    if (SpellBonusEntry const* curBonus = ResolveSpellBonusEntry(spellId, bonusId))
    {
        SpellBonusEntry origBonus = *curBonus;
        auto origBonusIt = _originalBonuses.find(bonusId);
        if (origBonusIt != _originalBonuses.end())
            origBonus = origBonusIt->second;

        lines.push_back("  [Coefficients - spell_bonus_data #" + std::to_string(bonusId) + "]");
        lines.push_back("  " + FormatCoeffLine("SPCoeff.Direct", origBonus.direct_damage, curBonus->direct_damage));
        lines.push_back("  " + FormatCoeffLine("SPCoeff.Dot",    origBonus.dot_damage,    curBonus->dot_damage));
        lines.push_back("  " + FormatCoeffLine("APCoeff.Direct", origBonus.ap_bonus,      curBonus->ap_bonus));
        lines.push_back("  " + FormatCoeffLine("APCoeff.Dot",    origBonus.ap_dot_bonus,  curBonus->ap_dot_bonus));
    }
    else
    {
        lines.push_back("  [Coefficients]: Default WotLK formula (no spell_bonus_data row)");
    }

    auto hookIt = _playerOnlyRules.find(spellId);
    if (hookIt != _playerOnlyRules.end())
    {
        lines.push_back("  [PlayersOnly Hooks Active]");
        if (!hookIt->second.directDamageOps.empty())
            lines.push_back("    DirectDamageMod: " + FormatMathOps(hookIt->second.directDamageOps));
        if (!hookIt->second.dotDamageOps.empty())
            lines.push_back("    DotDamageMod:    " + FormatMathOps(hookIt->second.dotDamageOps));
        if (!hookIt->second.healOps.empty())
            lines.push_back("    HealMod:         " + FormatMathOps(hookIt->second.healOps));
        if (!hookIt->second.durationOps.empty())
            lines.push_back("    Duration:        " + FormatMathOps(hookIt->second.durationOps));
        if (hookIt->second.extraCasts > 0)
            lines.push_back("    ExtraCasts:      +" + std::to_string(hookIt->second.extraCasts));

        auto formatDelta = [](std::string const& label, double val)
        {
            std::ostringstream oss;
            oss << "    " << label << ": " << std::showpos << std::fixed << std::setprecision(3) << val;
            return oss.str();
        };
        if (std::fabs(hookIt->second.extraSpDirect) > 0.0001)
            lines.push_back(formatDelta("Extra SPCoeff.Direct", hookIt->second.extraSpDirect));
        if (std::fabs(hookIt->second.extraSpDot) > 0.0001)
            lines.push_back(formatDelta("Extra SPCoeff.Dot", hookIt->second.extraSpDot));
        if (std::fabs(hookIt->second.extraApDirect) > 0.0001)
            lines.push_back(formatDelta("Extra APCoeff.Direct", hookIt->second.extraApDirect));
        if (std::fabs(hookIt->second.extraApDot) > 0.0001)
            lines.push_back(formatDelta("Extra APCoeff.Dot", hookIt->second.extraApDot));
    }
    else
    {
        lines.push_back("  [PlayersOnly Hooks]: None");
    }

    auto npcIt = _npcCompensations.find(spellId);
    if (_protectNPCs && npcIt != _npcCompensations.end())
    {
        std::ostringstream oss;
        oss << std::fixed << std::setprecision(3);
        oss << "  [NPC Guard Active] Direct: x" << npcIt->second.directMultiplier
            << " | DoT: x" << npcIt->second.dotMultiplier
            << " | Heal: x" << npcIt->second.healMultiplier;
        lines.push_back(oss.str());
    }
    else
    {
        lines.push_back("  [NPC Guard]: " + std::string(_protectNPCs ? "Enabled (No counter-scale needed)" : "Disabled"));
    }

    lines.push_back("============================================================");
    return lines;
}

bool ClassBalancingMgr::ParseMathExpr(std::string const& expr, MathOp& outOp) const
{
    if (expr.size() < 2)
        return false;

    char op = expr[0];
    if (op != '+' && op != '-' && op != '*' && op != '/')
        return false;

    try
    {
        outOp.op = op;
        outOp.operand = std::stod(expr.substr(1));
        return true;
    }
    catch (...)
    {
        return false;
    }
}

double ClassBalancingMgr::ComputeFloatMath(double baseValue, char op, double operand, bool allowNegative) const
{
    double result = baseValue;
    switch (op)
    {
        case '+': result += operand; break;
        case '-': result -= operand; break;
        case '*': result *= operand; break;
        case '/':
            if (operand != 0.0)
                result /= operand;
            break;
        default:
            return baseValue;
    }

    if (!allowNegative && result < 0.0)
        result = 0.0;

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
    if (!ParseMathExpr(expr, mathOp))
        return false;

    char op = mathOp.op;
    double operand = mathOp.operand;

    if (key == "Effect0.BasePoints")
        spellInfo->Effects[0].BasePoints = ComputeMath(spellInfo->Effects[0].BasePoints, op, operand, true);
    else if (key == "Effect1.BasePoints")
        spellInfo->Effects[1].BasePoints = ComputeMath(spellInfo->Effects[1].BasePoints, op, operand, true);
    else if (key == "Effect2.BasePoints")
        spellInfo->Effects[2].BasePoints = ComputeMath(spellInfo->Effects[2].BasePoints, op, operand, true);
    else if (key == "Effect0.Amplitude")
        spellInfo->Effects[0].Amplitude = ComputeMath(spellInfo->Effects[0].Amplitude, op, operand, false);
    else if (key == "Effect1.Amplitude")
        spellInfo->Effects[1].Amplitude = ComputeMath(spellInfo->Effects[1].Amplitude, op, operand, false);
    else if (key == "Effect2.Amplitude")
        spellInfo->Effects[2].Amplitude = ComputeMath(spellInfo->Effects[2].Amplitude, op, operand, false);
    else if (key == "Cooldown")
        spellInfo->RecoveryTime = ComputeMath(spellInfo->RecoveryTime, op, operand, false);
    else if (key == "CategoryCooldown")
        spellInfo->CategoryRecoveryTime = ComputeMath(spellInfo->CategoryRecoveryTime, op, operand, false);
    else if (key == "ManaCost")
        spellInfo->ManaCost = ComputeMath(spellInfo->ManaCost, op, operand, false);
    else if (key == "ManaCostPct")
        spellInfo->ManaCostPercentage = ComputeMath(spellInfo->ManaCostPercentage, op, operand, false);
    else if (key == "ProcChance")
    {
        spellInfo->ProcChance = ComputeMath(spellInfo->ProcChance, op, operand, false);

        if (SpellProcEntry const* constProc = GetSpellProcEntrySafe(spellInfo))
        {
            BackupSpellProc(spellInfo->Id, constProc);
            SpellProcEntry* mutableProc = const_cast<SpellProcEntry*>(constProc);

            if (mutableProc->Chance > 0.0f)
            {
                double updated = ComputeFloatMath(static_cast<double>(mutableProc->Chance), op, operand, false);
                mutableProc->Chance = static_cast<float>(updated);
            }
            else
            {
                mutableProc->Chance = static_cast<float>(spellInfo->ProcChance);
            }
        }
    }
    else if (key == "ProcsPerMinute")
    {
        if (SpellProcEntry const* constProc = GetSpellProcEntrySafe(spellInfo))
        {
            BackupSpellProc(spellInfo->Id, constProc);
            SpellProcEntry* mutableProc = const_cast<SpellProcEntry*>(constProc);
            double updated = ComputeFloatMath(static_cast<double>(mutableProc->ProcsPerMinute), op, operand, false);
            mutableProc->ProcsPerMinute = static_cast<float>(updated);
        }
        else
        {
            return false;
        }
    }
    else if (key == "ProcCooldown")
    {
        if (SpellProcEntry const* constProc = GetSpellProcEntrySafe(spellInfo))
        {
            BackupSpellProc(spellInfo->Id, constProc);
            SpellProcEntry* mutableProc = const_cast<SpellProcEntry*>(constProc);
            int64 curMs = ExtractProcCooldownMs(mutableProc->Cooldown);
            int64 newMs = ComputeMath(curMs, op, operand, false);
            AssignProcCooldownMs(mutableProc->Cooldown, newMs);
        }
        else
        {
            return false;
        }
    }
    else if (key == "StackAmount")
        spellInfo->StackAmount = ComputeMath(spellInfo->StackAmount, op, operand, false);
    else
        return false;

    if (_debugLog)
        LOG_INFO("module", ">> [ClassBalancing] Spell {} ({}): {} -> {}", spellInfo->Id, spellInfo->SpellName[0], key, expr);

    return true;
}

void ClassBalancingMgr::ApplyDirectDamageHooks(Unit* attacker, int32& damage, SpellInfo const* spellInfo) const
{
    if (!_enabled || !attacker || !spellInfo || damage <= 0)
        return;

    if (IsPlayerOrPlayerOwned(attacker))
    {
        auto it = _playerOnlyRules.find(spellInfo->Id);
        if (it == _playerOnlyRules.end())
            return;

        PlayerOnlyRule const& rule = it->second;

        // 1. Extra SP / AP scaling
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

        // 2. Direct damage math modifiers
        for (MathOp const& mathOp : rule.directDamageOps)
            damage = ComputeMath(damage, mathOp.op, mathOp.operand, false);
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
    if (!_enabled || !attacker || !spellInfo || damage == 0)
        return;

    if (IsPlayerOrPlayerOwned(attacker))
    {
        auto it = _playerOnlyRules.find(spellInfo->Id);
        if (it == _playerOnlyRules.end())
            return;

        PlayerOnlyRule const& rule = it->second;

        // 1. Extra DoT SP / AP scaling per tick
        double extraBonus = 0.0;
        if (std::fabs(rule.extraSpDot) > 0.0001)
            extraBonus += rule.extraSpDot * static_cast<double>(attacker->SpellBaseDamageBonusDone(spellInfo->GetSchoolMask()));

        if (std::fabs(rule.extraApDot) > 0.0001)
        {
            WeaponAttackType attType = (spellInfo->DmgClass == SPELL_DAMAGE_CLASS_RANGED) ? RANGED_ATTACK : BASE_ATTACK;
            extraBonus += rule.extraApDot * static_cast<double>(attacker->GetTotalAttackPowerValue(attType));
        }

        if (extraBonus != 0.0)
        {
            double adjusted = std::max(0.0, static_cast<double>(damage) + extraBonus);
            damage = static_cast<uint32>(std::llround(adjusted));
        }

        // 2. DoT math modifiers
        for (MathOp const& mathOp : rule.dotDamageOps)
            damage = ComputeMath(damage, mathOp.op, mathOp.operand, false);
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
    if (!_enabled || !healer || !spellInfo || heal == 0)
        return;

    if (IsPlayerOrPlayerOwned(healer))
    {
        auto it = _playerOnlyRules.find(spellInfo->Id);
        if (it == _playerOnlyRules.end())
            return;

        PlayerOnlyRule const& rule = it->second;

        // 1. Extra Heal SP / AP scaling
        double extraBonus = 0.0;
        bool isHotOnly = HasHotEffect(spellInfo) && !HasDirectHealEffect(spellInfo);
        double spDelta = isHotOnly ? rule.extraSpDot : rule.extraSpDirect;
        double apDelta = isHotOnly ? rule.extraApDot : rule.extraApDirect;

        if (std::fabs(spDelta) > 0.0001)
            extraBonus += spDelta * static_cast<double>(healer->SpellBaseHealingBonusDone(spellInfo->GetSchoolMask()));

        if (std::fabs(apDelta) > 0.0001)
            extraBonus += apDelta * static_cast<double>(healer->GetTotalAttackPowerValue(BASE_ATTACK));

        if (extraBonus != 0.0)
        {
            double adjusted = std::max(0.0, static_cast<double>(heal) + extraBonus);
            heal = static_cast<uint32>(std::llround(adjusted));
        }

        // 2. Heal math modifiers
        for (MathOp const& mathOp : rule.healOps)
            heal = ComputeMath(heal, mathOp.op, mathOp.operand, false);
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
    if (!_enabled || s_extraCastDepth > 0 || !caster || !spellInfo || !IsPlayerOrPlayerOwned(caster))
        return;

    auto it = _playerOnlyRules.find(spellInfo->Id);
    if (it == _playerOnlyRules.end() || it->second.extraCasts == 0)
        return;

    Unit* target = spell ? spell->m_targets.GetUnitTarget() : nullptr;
    if (!target)
        target = spellInfo->IsPositive() ? caster : caster->GetVictim();

    if (!target || !target->IsAlive() || !caster->IsAlive())
        return;

    ExtraCastGuard guard(s_extraCastDepth);
    uint32 count = std::min<uint32>(MAX_EXTRA_CASTS, it->second.extraCasts);

    for (uint32 i = 0; i < count; ++i)
    {
        if (!caster->IsAlive() || !target->IsAlive())
            break;

        caster->CastSpell(target, spellInfo->Id, true);
    }
}

void ClassBalancingMgr::ApplyCooldownResetHook(Unit* caster, SpellInfo const* spellInfo) const
{
    if (!_enabled || s_extraCastDepth > 0 || !caster || !spellInfo)
        return;

    if (!_zeroCooldownSpellIds.count(spellInfo->Id))
        return;

    Player* player = caster->ToPlayer();
    if (!player || !player->GetSession())
        return;

    player->m_Events.AddEventAtOffset(new ClearClientCooldownEvent(player->GetGUID(), spellInfo->Id), std::chrono::milliseconds(50));
}

void ClassBalancingMgr::ApplyDurationHook(Aura const* aura, int32& maxDuration) const
{
    if (!_enabled || !aura || maxDuration <= 0)
        return;

    Unit* caster = aura->GetCaster();
    if (!IsPlayerOrPlayerOwned(caster))
        return;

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

    void OnStartup() override
    {
        sClassBalancingMgr->LoadConfig(true);
    }

    void OnAfterConfigLoad(bool reload) override
    {
        if (reload)
            sClassBalancingMgr->LoadConfig(true);
    }
};

class ClassBalancingUnitScript : public UnitScript
{
public:
    ClassBalancingUnitScript() : UnitScript("ClassBalancingUnitScript") { }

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

void AddClassBalancingCoreScripts()
{
    new ClassBalancingWorldScript();
    new ClassBalancingUnitScript();
    new ClassBalancingSpellScript();
}