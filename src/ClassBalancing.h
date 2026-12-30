#ifndef MOD_CLASS_BALANCING_H
#define MOD_CLASS_BALANCING_H

#include "Define.h"
#include "ObjectGuid.h"
#include "SpellInfo.h"
#include "SpellMgr.h"
#include <set>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

class Aura;
class Player;
class Spell;
class Unit;

struct OriginalSpellData
{
    int32 BasePoints[MAX_SPELL_EFFECTS] = { 0, 0, 0 };
    uint32 Amplitude[MAX_SPELL_EFFECTS] = { 0, 0, 0 };
    uint32 RecoveryTime = 0;
    uint32 CategoryRecoveryTime = 0;
    uint32 ManaCost = 0;
    uint32 ManaCostPercentage = 0;
    uint32 ProcChance = 0;
    uint32 StackAmount = 0;
};

struct MathOp
{
    char op = '*';
    double operand = 1.0;
};

struct PlayerOnlyRule
{
    std::vector<MathOp> directDamageOps;
    std::vector<MathOp> dotDamageOps;
    std::vector<MathOp> healOps;
    std::vector<MathOp> durationOps;

    uint32 extraCasts = 0;

    // Extra SP/AP coefficient deltas applied strictly to Players/Playerbots/Pets
    double extraSpDirect = 0.0;
    double extraSpDot = 0.0;
    double extraApDirect = 0.0;
    double extraApDot = 0.0;
};

struct NpcCompensation
{
    double directMultiplier = 1.0;
    double dotMultiplier = 1.0;
    double healMultiplier = 1.0;
};

class ClassBalancingMgr
{
public:
    static ClassBalancingMgr* instance();
    static SpellProcEntry const* GetSpellProcEntrySafe(SpellInfo const* spellInfo);
    static int64 GetSpellProcCooldownMs(SpellProcEntry const* entry);

    void LoadConfig(bool reloadFromConf = true);
    void RestoreAll();
    void ApplyAllFromDirectory(std::string const& rootDir);
    uint32 ExportAllConfigs(bool force);
    std::vector<std::string> InspectSpell(uint32 spellId) const;

    // Profile Management (configs/modules/class_balancing/profiles/)
    std::vector<std::string> GetAvailableProfiles() const;
    std::string const& GetActiveProfile() const { return _activeProfile; }
    bool SetActiveProfile(std::string const& profileName, std::string& outMessage);

    // Addon Tooltip Sync (CHAT_MSG_ADDON)
    void RegisterAddonSubscriber(Player* player);
    void SendAddonSyncToPlayer(Player* player) const;
    void BroadcastAddonSync();

    // UnitScript & SpellSC Hooks
    void ApplyDirectDamageHooks(Unit* attacker, int32& damage, SpellInfo const* spellInfo) const;
    void ApplyDotDamageHooks(Unit* attacker, uint32& damage, SpellInfo const* spellInfo) const;
    void ApplyHealHooks(Unit* healer, uint32& heal, SpellInfo const* spellInfo) const;
    void ApplyExtraCastsHook(Spell* spell, Unit* caster, SpellInfo const* spellInfo) const;
    void ApplyCooldownResetHook(Unit* caster, SpellInfo const* spellInfo) const;
    void ApplyDurationHook(Aura const* aura, int32& maxDuration) const;

private:
    void BackupSpell(SpellInfo const* spellInfo);
    void BackupSpellBonus(uint32 bonusSpellId, SpellBonusEntry const* entry);
    void BackupSpellProc(uint32 spellId, SpellProcEntry const* entry);
    void ParseIniFile(std::string const& filePath);
    void ProcessSpellBlock(uint32 spellId, std::vector<std::pair<std::string, std::string>> const& entries, std::string const& filePath);
    void BuildNpcCompensation(uint32 spellId, SpellInfo const* patchedSpell);
    void RebuildAddonTooltipCache();
    void SendAddonPacket(Player* player, std::string const& payload) const;
    bool ApplyOperation(SpellInfo* spellInfo, std::string const& key, std::string const& expr);
    bool ApplyCoefficientOperation(SpellInfo const* spellInfo, std::string const& key, MathOp const& mathOp, bool usePlayerOnlyHook);
    bool ParseMathExpr(std::string const& expr, MathOp& outOp) const;

    template <typename T>
    T ComputeMath(T baseValue, char op, double operand, bool allowNegative) const;

    double ComputeFloatMath(double baseValue, char op, double operand, bool allowNegative) const;

    bool _enabled = true;
    bool _protectNPCs = true;
    bool _forcePlayersOnly = false;
    bool _debugLog = false;
    std::string _configDir;
    std::string _activeProfile;
    uint32 _patchedFieldsCount = 0;

    std::unordered_map<uint32, OriginalSpellData> _originals;
    std::unordered_map<uint32, SpellBonusEntry> _originalBonuses;
    std::unordered_map<uint32, SpellProcEntry> _originalProcs;
    std::unordered_map<uint32, PlayerOnlyRule> _playerOnlyRules;
    std::unordered_map<uint32, NpcCompensation> _npcCompensations;

    std::set<uint32> _touchedSpellIds;
    std::set<uint32> _zeroCooldownSpellIds;
    std::unordered_map<uint32, std::vector<std::string>> _addonTooltipLines;
    std::set<ObjectGuid> _addonSubscribers;
};

#define sClassBalancingMgr ClassBalancingMgr::instance()

#endif // MOD_CLASS_BALANCING_H