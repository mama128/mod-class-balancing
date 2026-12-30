local ADDON_NAME   = "ClassBalancingTooltip"
local ADDON_PREFIX = "MCB"

local MCB = {
    enabled = true,
    byId = {},
    byName = {},
    syncedCount = 0
}

local RefreshOptionsPanel

local function ResetData()
    MCB.byId = {}
    MCB.byName = {}
    MCB.syncedCount = 0
end

local function AddModification(spellId, text)
    if not spellId or not text or text == "" then
        return
    end

    if not MCB.byId[spellId] then
        MCB.byId[spellId] = {}
    end
    table.insert(MCB.byId[spellId], text)

    local locName, locRank = GetSpellInfo(spellId)
    if locName and locName ~= "" then
        if not MCB.byName[locName] then
            MCB.byName[locName] = {}
        end
        if not MCB.byName[locName][spellId] then
            MCB.byName[locName][spellId] = {
                rank = locRank or "",
                lines = MCB.byId[spellId]
            }
        end
    end
end

local function AppendLinesBySpellId(tooltip, spellId)
    if not MCB.enabled or not spellId or tooltip._mcbStamped then
        return
    end

    local lines = MCB.byId[spellId]
    if not lines or #lines == 0 then
        return
    end

    tooltip._mcbStamped = true
    tooltip:AddLine(" ")
    tooltip:AddLine("|cff00ccff[Class Balancing]|r")
    for _, line in ipairs(lines) do
        tooltip:AddLine("  " .. line, 0.25, 1.0, 0.45, true)
    end
    tooltip:Show()
end

local function AppendLinesByTalent(tooltip, talentName, currentRank)
    if not MCB.enabled or not talentName or tooltip._mcbStamped then
        return
    end

    local entries = MCB.byName[talentName]
    if not entries then
        return
    end

    local sortedIds = {}
    for sid in pairs(entries) do
        table.insert(sortedIds, sid)
    end
    table.sort(sortedIds)

    if #sortedIds == 0 then
        return
    end

    tooltip._mcbStamped = true
    tooltip:AddLine(" ")
    tooltip:AddLine("|cff00ccff[Class Balancing]|r")

    for _, sid in ipairs(sortedIds) do
        local info = entries[sid]
        local rankTag = (info.rank and info.rank ~= "") and (" (" .. info.rank .. ")") or ""
        if #sortedIds > 1 or (currentRank and currentRank == 0) then
            tooltip:AddLine("  |cffffd100" .. talentName .. rankTag .. ":|r")
        end
        for _, line in ipairs(info.lines) do
            tooltip:AddLine("    " .. line, 0.25, 1.0, 0.45, true)
        end
    end
    tooltip:Show()
end

local function HandleSpellTooltip(tooltip)
    if not MCB.enabled or tooltip._mcbStamped then
        return
    end

    local name, rank, spellId = tooltip:GetSpell()
    if not spellId and name then
        local link = GetSpellLink(name, rank)
        if link then
            spellId = tonumber(string.match(link, "spell:(%d+)"))
        end
    end

    if spellId and MCB.byId[spellId] then
        AppendLinesBySpellId(tooltip, spellId)
    end
end

-- Hook standard Spellbook, Action Bars, Macros, and Chat Spell Links
GameTooltip:HookScript("OnTooltipCleared", function(self) self._mcbStamped = nil end)
GameTooltip:HookScript("OnTooltipSetSpell", HandleSpellTooltip)

if ItemRefTooltip then
    ItemRefTooltip:HookScript("OnTooltipCleared", function(self) self._mcbStamped = nil end)
    ItemRefTooltip:HookScript("OnTooltipSetSpell", HandleSpellTooltip)
end

-- Hook Talents (Player & Hunter Pet Talent Frame)
hooksecurefunc(GameTooltip, "SetTalent", function(self, tabIndex, talentIndex, inspect, pet)
    local name, _, _, _, rank = GetTalentInfo(tabIndex, talentIndex, inspect, pet)
    if name then
        AppendLinesByTalent(self, name, rank)
    end
end)

-- Hook Glyphs
hooksecurefunc(GameTooltip, "SetGlyph", function(self, id)
    local _, _, glyphSpellId = GetGlyphSocketInfo(id)
    if glyphSpellId then
        AppendLinesBySpellId(self, glyphSpellId)
    end
end)

-- Hook Buffs & Debuffs
hooksecurefunc(GameTooltip, "SetUnitAura", function(self, unit, index, filter)
    local _, _, _, _, _, _, _, _, _, _, spellId = UnitAura(unit, index, filter)
    if spellId then
        AppendLinesBySpellId(self, spellId)
    end
end)

hooksecurefunc(GameTooltip, "SetUnitBuff", function(self, unit, index, filter)
    local _, _, _, _, _, _, _, _, _, _, spellId = UnitBuff(unit, index, filter)
    if spellId then
        AppendLinesBySpellId(self, spellId)
    end
end)

hooksecurefunc(GameTooltip, "SetUnitDebuff", function(self, unit, index, filter)
    local _, _, _, _, _, _, _, _, _, _, spellId = UnitDebuff(unit, index, filter)
    if spellId then
        AppendLinesBySpellId(self, spellId)
    end
end)

-- Sync Frame & Event Handling
local frame = CreateFrame("Frame")
local syncTimer = nil

local function RequestSync()
    SendChatMessage(".cb sync", "SAY")
end

local function SetTooltipsEnabled(val)
    MCB.enabled = val and true or false
    if type(ClassBalancingTooltipDB) == "table" then
        ClassBalancingTooltipDB.enabled = MCB.enabled
    end
    if RefreshOptionsPanel then
        RefreshOptionsPanel()
    end
end

frame:RegisterEvent("ADDON_LOADED")
frame:RegisterEvent("CHAT_MSG_ADDON")
frame:RegisterEvent("PLAYER_ENTERING_WORLD")

frame:SetScript("OnEvent", function(self, event, arg1, arg2)
    if event == "ADDON_LOADED" and arg1 == ADDON_NAME then
        if type(ClassBalancingTooltipDB) ~= "table" then
            ClassBalancingTooltipDB = { enabled = true }
        end
        if ClassBalancingTooltipDB.enabled == nil then
            ClassBalancingTooltipDB.enabled = true
        end
        MCB.enabled = ClassBalancingTooltipDB.enabled
        if RefreshOptionsPanel then
            RefreshOptionsPanel()
        end
    elseif event == "PLAYER_ENTERING_WORLD" then
        syncTimer = 1.5
        self:SetScript("OnUpdate", function(f, elapsed)
            syncTimer = syncTimer - elapsed
            if syncTimer <= 0 then
                f:SetScript("OnUpdate", nil)
                RequestSync()
            end
        end)
    elseif event == "CHAT_MSG_ADDON" and arg1 == ADDON_PREFIX then
        local msg = arg2 or ""
        if msg == "CLEAR" then
            ResetData()
            if RefreshOptionsPanel then
                RefreshOptionsPanel()
            end
        elseif string.sub(msg, 1, 2) == "B|" then
            local payload = string.sub(msg, 3)
            for entry in string.gmatch(payload, "[^^]+") do
                local sidStr, text = string.match(entry, "^(%d+)=(.+)$")
                if sidStr and text then
                    AddModification(tonumber(sidStr), text)
                end
            end
        elseif string.sub(msg, 1, 4) == "END|" then
            MCB.syncedCount = tonumber(string.sub(msg, 5)) or 0
            if RefreshOptionsPanel then
                RefreshOptionsPanel()
            end
        end
    end
end)

-- Blizzard Interface -> AddOns Options Panel
local optPanel = CreateFrame("Frame", "MCB_InterfaceOptionsPanel", UIParent)
optPanel.name = "Class Balancing Tooltip"

local optTitle = optPanel:CreateFontString(nil, "ARTWORK", "GameFontNormalLarge")
optTitle:SetPoint("TOPLEFT", 16, -16)
optTitle:SetText("|cff00ccffClass Balancing Tooltip|r  |cff888888v1.1.0|r")

local optDesc = optPanel:CreateFontString(nil, "ARTWORK", "GameFontHighlightSmall")
optDesc:SetPoint("TOPLEFT", optTitle, "BOTTOMLEFT", 0, -6)
optDesc:SetWidth(355)
optDesc:SetJustifyH("LEFT")
optDesc:SetText("Displays live server-side mod-class-balancing changes directly below native Blizzard tooltips (Spellbook, Action Bars, Macros, Chat Links, Talents, Glyphs, and Auras).")

local optStatus = optPanel:CreateFontString(nil, "ARTWORK", "GameFontHighlight")
optStatus:SetPoint("TOPLEFT", optDesc, "BOTTOMLEFT", 0, -16)
optStatus:SetText("Synced spells: 0  |  Tooltips: Enabled")

local optEnableCB = CreateFrame("CheckButton", "MCB_OptEnableCB", optPanel, "UICheckButtonTemplate")
optEnableCB:SetSize(24, 24)
optEnableCB:SetPoint("TOPLEFT", optStatus, "BOTTOMLEFT", 0, -14)
local optEnableLbl = optEnableCB:CreateFontString(nil, "ARTWORK", "GameFontHighlight")
optEnableLbl:SetPoint("LEFT", optEnableCB, "RIGHT", 4, 0)
optEnableLbl:SetText("Show [Class Balancing] block on tooltips")
optEnableCB:SetScript("OnClick", function(self)
    SetTooltipsEnabled(self:GetChecked())
end)

local optSyncBtn = CreateFrame("Button", nil, optPanel, "UIPanelButtonTemplate")
optSyncBtn:SetSize(180, 24)
optSyncBtn:SetPoint("TOPLEFT", optEnableCB, "BOTTOMLEFT", 0, -14)
optSyncBtn:SetText("Resync with Server (.cb sync)")
optSyncBtn:SetScript("OnClick", function()
    RequestSync()
    DEFAULT_CHAT_FRAME:AddMessage("|cff00ccff[Class Balancing]|r Sync requested from server.")
end)

local optCmdNote = optPanel:CreateFontString(nil, "ARTWORK", "GameFontDisableSmall")
optCmdNote:SetPoint("TOPLEFT", optSyncBtn, "BOTTOMLEFT", 0, -16)
optCmdNote:SetWidth(355)
optCmdNote:SetJustifyH("LEFT")
optCmdNote:SetText("Slash commands: /cb (show synced count) | /cb sync (request fresh sync) | /cb toggle (enable/disable tooltips)")

RefreshOptionsPanel = function()
    local stateStr = MCB.enabled and "|cff00ff00Enabled|r" or "|cffff4444Disabled|r"
    optStatus:SetText("Synced spells: |cffffd700" .. tostring(MCB.syncedCount) .. "|r   |   Tooltips: " .. stateStr)
    optEnableCB:SetChecked(MCB.enabled)
end

optPanel:SetScript("OnShow", RefreshOptionsPanel)
optPanel.refresh = RefreshOptionsPanel
InterfaceOptions_AddCategory(optPanel)

-- Slash commands: /cb sync | /cb toggle | /cb status
SLASH_CLASSBALANCING1 = "/cb"
SlashCmdList["CLASSBALANCING"] = function(cmd)
    cmd = string.lower(cmd or "")
    if cmd == "sync" then
        RequestSync()
        DEFAULT_CHAT_FRAME:AddMessage("|cff00ccff[Class Balancing]|r Sync requested from server.")
    elseif cmd == "toggle" then
        SetTooltipsEnabled(not MCB.enabled)
        DEFAULT_CHAT_FRAME:AddMessage("|cff00ccff[Class Balancing]|r Tooltips " .. (MCB.enabled and "|cff00ff00enabled|r." or "|cffff4444disabled|r."))
    else
        DEFAULT_CHAT_FRAME:AddMessage("|cff00ccff[Class Balancing]|r Synced spells: " .. tostring(MCB.syncedCount) .. " | Commands: /cb sync, /cb toggle")
    end
end
