#include "ClassBalancing.h"
#include "Chat.h"
#include "ChatCommand.h"
#include "Player.h"
#include "ScriptMgr.h"
#include <algorithm>
#include <cctype>
#include <string>
#include <vector>

using namespace Acore::ChatCommands;

class ClassBalancingCommandScript : public CommandScript
{
public:
    ClassBalancingCommandScript() : CommandScript("ClassBalancingCommandScript") { }

    ChatCommandTable GetCommands() const override
    {
        static ChatCommandTable cbSubTable =
        {
            { "export",    HandleExportCommand,    SEC_ADMINISTRATOR, Console::Yes },
            { "reload",    HandleReloadCommand,    SEC_ADMINISTRATOR, Console::Yes },
            { "toggle",    HandleToggleCommand,    SEC_ADMINISTRATOR, Console::Yes },
            { "opt",       HandleOptCommand,       SEC_ADMINISTRATOR, Console::Yes },
            { "class",     HandleClassCommand,     SEC_ADMINISTRATOR, Console::Yes },
            { "set",       HandleSetSpellCommand,  SEC_ADMINISTRATOR, Console::Yes },
            { "resetlive", HandleResetLiveCommand, SEC_ADMINISTRATOR, Console::Yes },
            { "save",      HandleSaveCommand,      SEC_ADMINISTRATOR, Console::Yes },
            { "inspect",   HandleInspectCommand,   SEC_ADMINISTRATOR, Console::Yes },
            { "profile",   HandleProfileCommand,   SEC_ADMINISTRATOR, Console::Yes },
            { "sync",      HandleSyncCommand,      SEC_PLAYER,        Console::No  }
        };

        static ChatCommandTable commandTable =
        {
            { "cb", cbSubTable }
        };

        return commandTable;
    }

    static bool HandleExportCommand(ChatHandler* handler, Optional<std::string> mode)
    {
        bool force = mode.has_value() && (*mode == "force");
        uint32 count = sClassBalancingMgr->ExportAllConfigs(force);

        if (count > 0)
            handler->PSendSysMessage("[ClassBalancing] Exported {} .ini files successfully.", count);
        else
            handler->PSendSysMessage("[ClassBalancing] No files written (files already exist). Use '.cb export force' to overwrite.");

        return true;
    }

    static bool HandleReloadCommand(ChatHandler* handler)
    {
        sClassBalancingMgr->LoadConfig(false);
        std::string active = sClassBalancingMgr->GetActiveProfile();
        handler->PSendSysMessage("[ClassBalancing] Reloaded all .ini spell modifications from disk (active profile: '{}').",
            active.empty() ? "none" : active);
        return true;
    }

    static bool HandleToggleCommand(ChatHandler* handler)
    {
        bool state = sClassBalancingMgr->ToggleEnabled();
        handler->PSendSysMessage("[ClassBalancing] Module is now: {}", state ? "ENABLED" : "DISABLED");
        return true;
    }

    static bool HandleOptCommand(ChatHandler* handler, Optional<std::string> keyArg, Optional<std::string> valArg)
    {
        if (!keyArg)
        {
            handler->SendSysMessage("[ClassBalancing] Usage: .cb opt <protectnpcs|forceplayersonly|debuglog> [on|off|toggle]");
            return true;
        }
        std::string msg;
        sClassBalancingMgr->SetOption(*keyArg, valArg.value_or("toggle"), msg);
        handler->SendSysMessage(msg.c_str());
        return true;
    }

    static bool HandleClassCommand(ChatHandler* handler, Optional<std::string> classArg, Optional<std::string> statArg, Optional<float> valArg)
    {
        if (!classArg || !statArg)
        {
            handler->SendSysMessage("[ClassBalancing] Usage: .cb class <warrior|paladin|hunter|rogue|priest|dk|shaman|mage|warlock|druid|all> <melee|direct|dot|heal|all|reset> [mult]");
            return true;
        }
        std::string sLow = *statArg;
        std::transform(sLow.begin(), sLow.end(), sLow.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        bool isReset = (sLow == "reset");
        if (!isReset && !valArg)
        {
            handler->SendSysMessage("[ClassBalancing] Please specify a multiplier (0.05 - 10.0), or use 'reset'.");
            return false;
        }
        std::string msg;
        sClassBalancingMgr->SetClassMultiplier(*classArg, *statArg, valArg.value_or(1.0f), isReset, msg);
        handler->SendSysMessage(msg.c_str());
        return true;
    }

    static bool HandleSetSpellCommand(ChatHandler* handler, Optional<uint32> spellIdArg, Optional<std::string> keyArg, Optional<std::string> exprArg)
    {
        if (!spellIdArg || !keyArg)
        {
            handler->SendSysMessage("[ClassBalancing] Usage: .cb set <spellId> <key|reset> [expr]");
            handler->SendSysMessage("Keys: DirectDamageMod, DotDamageMod, DamageMod, HealMod, Cooldown, Duration, ManaCost, ManaCostPct, ProcChance, ProcsPerMinute, ProcCooldown, StackAmount, ExtraCasts, SPCoeff.Direct/Dot, APCoeff.Direct/Dot, Effect0..2.BasePoints");
            return true;
        }

        std::string kLow = *keyArg;
        std::transform(kLow.begin(), kLow.end(), kLow.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        std::string msg;

        if (kLow == "reset" || kLow == "clear")
        {
            sClassBalancingMgr->ResetLiveSpell(*spellIdArg, msg);
            handler->SendSysMessage(msg.c_str());
            return true;
        }

        if (!exprArg)
        {
            handler->SendSysMessage("[ClassBalancing] Missing expression (e.g. *1.25, +0.15, *0.5, +1).");
            return false;
        }

        sClassBalancingMgr->ApplyLiveSpellEdit(*spellIdArg, *keyArg, *exprArg, msg);
        handler->SendSysMessage(msg.c_str());
        if (Player* p = handler->GetPlayer())
            sClassBalancingMgr->SendAddonInspectToPlayer(p, *spellIdArg);
        return true;
    }

    static bool HandleResetLiveCommand(ChatHandler* handler)
    {
        std::string msg;
        sClassBalancingMgr->ResetLiveSpell(0, msg);
        handler->SendSysMessage(msg.c_str());
        return true;
    }

    static bool HandleSaveCommand(ChatHandler* handler, Optional<std::string> profileName)
    {
        std::string msg;
        sClassBalancingMgr->SaveLiveOverridesToProfile(profileName.value_or("live_overrides"), msg);
        handler->SendSysMessage(msg.c_str());
        return true;
    }

    static bool HandleInspectCommand(ChatHandler* handler, uint32 spellId)
    {
        std::vector<std::string> lines = sClassBalancingMgr->InspectSpell(spellId);
        for (std::string const& line : lines)
            handler->SendSysMessage(line.c_str());

        if (Player* player = handler->GetPlayer())
            sClassBalancingMgr->SendAddonInspectToPlayer(player, spellId);

        return true;
    }

    static bool HandleProfileCommand(ChatHandler* handler, Optional<std::string> profileArg)
    {
        if (!profileArg.has_value() || *profileArg == "list")
        {
            std::string active = sClassBalancingMgr->GetActiveProfile();
            handler->PSendSysMessage("[ClassBalancing] Active profile: {}", active.empty() ? "none" : active);

            std::vector<std::string> profiles = sClassBalancingMgr->GetAvailableProfiles();
            if (profiles.empty())
            {
                handler->SendSysMessage("[ClassBalancing] No profiles found. Place .ini files or folders inside '<ConfigDir>/profiles/'.");
            }
            else
            {
                std::string listStr;
                for (size_t i = 0; i < profiles.size(); ++i)
                {
                    if (i > 0) listStr += ", ";
                    listStr += profiles[i];
                    if (profiles[i] == active) listStr += " (active)";
                }
                handler->PSendSysMessage("[ClassBalancing] Available profiles: {}", listStr);
            }

            handler->SendSysMessage("[ClassBalancing] Usage: .cb profile <name|off|list>");
            return true;
        }

        std::string msg;
        sClassBalancingMgr->SetActiveProfile(*profileArg, msg);
        handler->SendSysMessage(msg.c_str());
        return true;
    }

    static bool HandleSyncCommand(ChatHandler* handler)
    {
        if (Player* player = handler->GetPlayer())
            sClassBalancingMgr->RegisterAddonSubscriber(player);

        return true;
    }
};

void AddClassBalancingCommandScripts()
{
    new ClassBalancingCommandScript();
}
