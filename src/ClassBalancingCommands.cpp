#include "ClassBalancing.h"
#include "Chat.h"
#include "ChatCommand.h"
#include "Player.h"
#include "ScriptMgr.h"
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
            { "export",  HandleExportCommand,  SEC_ADMINISTRATOR, Console::Yes },
            { "reload",  HandleReloadCommand,  SEC_ADMINISTRATOR, Console::Yes },
            { "inspect", HandleInspectCommand, SEC_ADMINISTRATOR, Console::Yes },
            { "profile", HandleProfileCommand, SEC_ADMINISTRATOR, Console::Yes },
            { "sync",    HandleSyncCommand,    SEC_PLAYER,        Console::No  }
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
        handler->PSendSysMessage("[ClassBalancing] Reloaded all .ini spell modifications from disk (active profile: '{}').",
            sClassBalancingMgr->GetActiveProfile().empty() ? "none" : sClassBalancingMgr->GetActiveProfile());
        return true;
    }

    static bool HandleInspectCommand(ChatHandler* handler, uint32 spellId)
    {
        std::vector<std::string> lines = sClassBalancingMgr->InspectSpell(spellId);
        for (std::string const& line : lines)
            handler->SendSysMessage(line.c_str());

        return true;
    }

    static bool HandleProfileCommand(ChatHandler* handler, Optional<std::string> profileArg)
    {
        if (!profileArg.has_value() || *profileArg == "list")
        {
            std::string const& active = sClassBalancingMgr->GetActiveProfile();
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
                    if (i > 0)
                        listStr += ", ";
                    listStr += profiles[i];
                    if (profiles[i] == active)
                        listStr += " (active)";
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