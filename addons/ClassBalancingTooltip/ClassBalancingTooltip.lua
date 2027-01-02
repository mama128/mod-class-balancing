--------------------------------------------------------------------------------
-- ClassBalancingTooltip (WoW 3.3.5a Companion Addon for mod-class-balancing v1.2.0)
-- Zero MPQ / Zero SQL - Real-time sync via CHAT_MSG_ADDON (prefix "MCB")
--------------------------------------------------------------------------------

local ADDON_NAME   = "ClassBalancingTooltip"
local ADDON_PREFIX = "MCB"

local CLASS_LIST = {
    { id = 1,  cmd = "warrior", label = "Warrior",      color = "|cffc79c6e" },
    { id = 2,  cmd = "paladin", label = "Paladin",      color = "|cfff58cba" },
    { id = 3,  cmd = "hunter",  label = "Hunter",       color = "|cffabd473" },
    { id = 4,  cmd = "rogue",   label = "Rogue",        color = "|cfffff569" },
    { id = 5,  cmd = "priest",  label = "Priest",       color = "|cffffffff" },
    { id = 6,  cmd = "dk",      label = "Death Knight", color = "|cffc41f3b" },
    { id = 7,  cmd = "shaman",  label = "Shaman",       color = "|cff0070de" },
    { id = 8,  cmd = "mage",    label = "Mage",         color = "|cff69ccf0" },
    { id = 9,  cmd = "warlock", label = "Warlock",      color = "|cff9482c9" },
    { id = 11, cmd = "druid",   label = "Druid",        color = "|cffff7d0a" },
}

local LIVE_EDIT_KEYS = {
    { key = "DirectDamageMod",    label = "Direct Damage",   hint = "*1.25" },
    { key = "DotDamageMod",       label = "DoT Damage",      hint = "*1.25" },
    { key = "DamageMod",          label = "All Damage",      hint = "*1.20" },
    { key = "HealMod",            label = "Healing",         hint = "*1.20" },
    { key = "Cooldown",           label = "Cooldown (ms)",   hint = "*0.5"  },
    { key = "Duration",           label = "Duration (ms)",   hint = "*1.5"  },
    { key = "ManaCostPct",        label = "Mana Cost (%)",   hint = "*0.75" },
    { key = "ProcChance",         label = "Proc Chance (%)", hint = "+15"   },
    { key = "ProcCooldown",       label = "Internal CD",     hint = "*0.5"  },
    { key = "ExtraCasts",         label = "Extra Casts",     hint = "+1"    },
    { key = "SPCoeff.Direct",     label = "SP Direct Coeff", hint = "+0.20" },
    { key = "APCoeff.Direct",     label = "AP Direct Coeff", hint = "+0.15" },
    { key = "Effect0.BasePoints", label = "Effect 0 Base",   hint = "*1.25" },
    { key = "Effect1.BasePoints", label = "Effect 1 Base",   hint = "*1.25" },
    { key = "StackAmount",        label = "Max Stacks",      hint = "+2"    },
}

local DEFAULT_DB = {
    enabled          = true,
    showItemTooltips = true,
    showMinimap      = true,
    minimapAngle     = 135,
    panelPoint       = { "CENTER", "UIParent", "CENTER", 0, 0 },
}

local MCB = {
    synced        = false,
    isAdmin       = false,
    enabled       = true,
    srvEnabled    = true,
    protectNPCs   = true,
    forcePlayers  = false,
    debugLog      = false,
    patchedFields = 0,
    syncedCount   = 0,
    liveEditsCnt  = 0,
    activeProfile = "",
    profiles      = {},
    classMults    = {},
    byId          = {},
    byName        = {},
    inspectLines  = {},
    inspectSpell  = 0,
    inspectName   = "",
    lastCastId    = 0,
    lastCastName  = "",
    selectedKeyIdx = 1,
    listPage      = 1,
    listSearch    = "",
}

for _, cm in ipairs(CLASS_LIST) do
    MCB.classMults[cm.id] = { melee = 1.0, direct = 1.0, dot = 1.0, heal = 1.0 }
end

local UI = {}

--------------------------------------------------------------------------------
-- Utility helpers
--------------------------------------------------------------------------------

local function PrintMsg(msg)
    DEFAULT_CHAT_FRAME:AddMessage("|cff00ccff[Class Balancing]|r " .. tostring(msg))
end

local function SendServerCmd(cmd)
    if not cmd or cmd == "" then return end
    SendChatMessage(cmd, "SAY")
end

local function ParseInputNumber(editBox, minVal, maxVal, isInt)
    local raw = (editBox and editBox:GetText()) or ""
    raw = string.gsub(raw, ",", ".")
    raw = string.gsub(raw, "^%s*(.-)%s*$", "%1")
    local num = tonumber(raw)
    if not num then return nil end
    if isInt then num = math.floor(num + 0.5) end
    if minVal and num < minVal then num = minVal end
    if maxVal and num > maxVal then num = maxVal end
    return num
end

local function SyncEditBoxText(eb, text)
    if eb and not eb:HasFocus() then eb:SetText(tostring(text)) end
end

local function CreateNumericBox(parent, name, width, maxLetters, onSubmit)
    local eb = CreateFrame("EditBox", name, parent, "InputBoxTemplate")
    eb:SetSize(width, 20)
    eb:SetAutoFocus(false)
    eb:SetMaxLetters(maxLetters or 8)
    eb:SetScript("OnEscapePressed", function(self) self:ClearFocus() end)
    eb:SetScript("OnEnterPressed", function(self)
        self:ClearFocus()
        if onSubmit then onSubmit(self) end
    end)
    return eb
end

local function ApplyBackdrop(frame, bgAlpha, borderR, borderG, borderB)
    frame:SetBackdrop({
        bgFile   = "Interface\\DialogFrame\\UI-DialogBox-Background",
        edgeFile = "Interface\\Tooltips\\UI-Tooltip-Border",
        tile     = true,
        tileSize = 16,
        edgeSize = 14,
        insets   = { left = 3, right = 3, top = 3, bottom = 3 },
    })
    frame:SetBackdropColor(0.06, 0.08, 0.11, bgAlpha or 0.94)
    frame:SetBackdropBorderColor(borderR or 0.25, borderG or 0.72, borderB or 0.95, 0.92)
end

local function FormatToggleBtn(btn, label, isOn)
    if not btn then return end
    if isOn then btn:SetText(label .. ": |cff40ff80ON|r")
    else btn:SetText(label .. ": |cff999999OFF|r") end
end

-- Forward declarations
local RefreshPanelUI
local RefreshModifiedListUI
local RefreshOptionsPanel
local UpdateMinimapPosition
local SelectTab

--------------------------------------------------------------------------------
-- 1. Tooltip Cache & Hooks (Spells, Talents, Glyphs, Auras, Items/Trinkets)
--------------------------------------------------------------------------------

local function ResetTooltipData()
    MCB.byId = {}
    MCB.byName = {}
    MCB.syncedCount = 0
end

local function AddModification(spellId, text)
    if not spellId or not text or text == "" then return end
    if not MCB.byId[spellId] then MCB.byId[spellId] = {} end
    table.insert(MCB.byId[spellId], text)

    local locName, locRank = GetSpellInfo(spellId)
    if locName and locName ~= "" then
        if not MCB.byName[locName] then MCB.byName[locName] = {} end
        if not MCB.byName[locName][spellId] then
            MCB.byName[locName][spellId] = { rank = locRank or "", lines = MCB.byId[spellId] }
        end
    end
end

local function AppendLinesBySpellId(tooltip, spellId)
    if not MCB.enabled or not spellId or tooltip._mcbStamped then return end
    local lines = MCB.byId[spellId]
    if not lines or #lines == 0 then return end

    tooltip._mcbStamped = true
    tooltip:AddLine(" ")
    tooltip:AddLine("|cff00ccff[Class Balancing]|r")
    for _, line in ipairs(lines) do
        tooltip:AddLine("  " .. line, 0.25, 1.0, 0.45, true)
    end
    tooltip:Show()
end

local function AppendLinesByName(tooltip, spellName, currentRank)
    if not MCB.enabled or not spellName or tooltip._mcbStamped then return end
    local entries = MCB.byName[spellName]
    if not entries then return end

    local sortedIds = {}
    for sid in pairs(entries) do table.insert(sortedIds, sid) end
    table.sort(sortedIds)
    if #sortedIds == 0 then return end

    tooltip._mcbStamped = true
    tooltip:AddLine(" ")
    tooltip:AddLine("|cff00ccff[Class Balancing]|r")
    for _, sid in ipairs(sortedIds) do
        local info = entries[sid]
        local rankTag = (info.rank and info.rank ~= "") and (" (" .. info.rank .. ")") or ""
        if #sortedIds > 1 or (currentRank and currentRank == 0) then
            tooltip:AddLine("  |cffffd100" .. spellName .. rankTag .. ":|r")
        end
        for _, line in ipairs(info.lines) do
            tooltip:AddLine("    " .. line, 0.25, 1.0, 0.45, true)
        end
    end
    tooltip:Show()
end

local function HandleSpellTooltip(tooltip)
    if not MCB.enabled or tooltip._mcbStamped then return end
    local name, rank, spellId = tooltip:GetSpell()
    if not spellId and name then
        local link = GetSpellLink(name, rank)
        if link then spellId = tonumber(string.match(link, "spell:(%d+)")) end
    end
    if spellId and MCB.byId[spellId] then
        AppendLinesBySpellId(tooltip, spellId)
    end
end

local function HandleItemTooltip(tooltip)
    if not MCB.enabled or tooltip._mcbStamped then return end
    if ClassBalancingTooltipDB and ClassBalancingTooltipDB.showItemTooltips == false then return end
    local _, link = tooltip:GetItem()
    if not link then return end
    local spellName = GetItemSpell(link)
    if spellName and MCB.byName[spellName] then
        AppendLinesByName(tooltip, spellName, nil)
    end
end

GameTooltip:HookScript("OnTooltipCleared", function(self) self._mcbStamped = nil end)
GameTooltip:HookScript("OnTooltipSetSpell", HandleSpellTooltip)
GameTooltip:HookScript("OnTooltipSetItem", HandleItemTooltip)

if ItemRefTooltip then
    ItemRefTooltip:HookScript("OnTooltipCleared", function(self) self._mcbStamped = nil end)
    ItemRefTooltip:HookScript("OnTooltipSetSpell", HandleSpellTooltip)
    ItemRefTooltip:HookScript("OnTooltipSetItem", HandleItemTooltip)
end

hooksecurefunc(GameTooltip, "SetTalent", function(self, tabIndex, talentIndex, inspect, pet)
    local name, _, _, _, rank = GetTalentInfo(tabIndex, talentIndex, inspect, pet)
    if name then AppendLinesByName(self, name, rank) end
end)

hooksecurefunc(GameTooltip, "SetGlyph", function(self, id)
    local _, _, glyphSpellId = GetGlyphSocketInfo(id)
    if glyphSpellId then AppendLinesBySpellId(self, glyphSpellId) end
end)

hooksecurefunc(GameTooltip, "SetUnitAura", function(self, unit, index, filter)
    local _, _, _, _, _, _, _, _, _, _, spellId = UnitAura(unit, index, filter)
    if spellId then AppendLinesBySpellId(self, spellId) end
end)

hooksecurefunc(GameTooltip, "SetUnitBuff", function(self, unit, index, filter)
    local _, _, _, _, _, _, _, _, _, _, spellId = UnitBuff(unit, index, filter)
    if spellId then AppendLinesBySpellId(self, spellId) end
end)

hooksecurefunc(GameTooltip, "SetUnitDebuff", function(self, unit, index, filter)
    local _, _, _, _, _, _, _, _, _, _, spellId = UnitDebuff(unit, index, filter)
    if spellId then AppendLinesBySpellId(self, spellId) end
end)

--------------------------------------------------------------------------------
-- 2. Main Control Panel (540 x 560 | 6 Full-Name Tabs, Zero Overflow)
--------------------------------------------------------------------------------

local panel = CreateFrame("Frame", "MCB_MainPanel", UIParent)
panel:SetSize(540, 560)
panel:SetPoint("CENTER", UIParent, "CENTER", 0, 0)
panel:SetFrameStrata("DIALOG")
panel:SetClampedToScreen(true)
panel:EnableMouse(true)
panel:SetMovable(true)
panel:RegisterForDrag("LeftButton")
ApplyBackdrop(panel, 0.95, 0.25, 0.72, 0.95)
panel:Hide()
tinsert(UISpecialFrames, "MCB_MainPanel")

panel:SetScript("OnDragStart", function(self) self:StartMoving() end)
panel:SetScript("OnDragStop", function(self)
    self:StopMovingOrSizing()
    local pt, _, relPt, x, y = self:GetPoint()
    if ClassBalancingTooltipDB then
        ClassBalancingTooltipDB.panelPoint = { pt, "UIParent", relPt, math.floor(x + 0.5), math.floor(y + 0.5) }
    end
end)

do
    local panelTitle = panel:CreateFontString(nil, "OVERLAY", "GameFontNormalLarge")
    panelTitle:SetPoint("TOPLEFT", 14, -12)
    panelTitle:SetText("|cff00ccffClass Balancing Control Panel|r  |cff888888v1.2.0|r")

    UI.panelSyncLabel = panel:CreateFontString(nil, "OVERLAY", "GameFontHighlightSmall")
    UI.panelSyncLabel:SetPoint("TOPRIGHT", -34, -15)
    UI.panelSyncLabel:SetText("|cffffaa00Syncing...|r")

    local panelCloseBtn = CreateFrame("Button", nil, panel, "UIPanelCloseButton")
    panelCloseBtn:SetPoint("TOPRIGHT", -4, -4)
end

local activeTab   = 1
local tabContents = {}
local tabButtons  = {}

SelectTab = function(idx)
    activeTab = idx
    for i = 1, 6 do
        if tabContents[i] then
            if i == idx then tabContents[i]:Show() else tabContents[i]:Hide() end
        end
        if tabButtons[i] then
            if i == idx then tabButtons[i]:Disable() else tabButtons[i]:Enable() end
        end
    end
    if idx == 5 and RefreshModifiedListUI then RefreshModifiedListUI() end
    if RefreshPanelUI then RefreshPanelUI() end
end

do
    local tabNames = { "Overview", "Classes", "Spell Editor", "Inspector", "Modified", "Options" }
    for i = 1, 6 do
        local tb = CreateFrame("Button", nil, panel, "UIPanelButtonTemplate")
        tb:SetSize(84, 22)
        tb:SetPoint("TOPLEFT", 10 + (i - 1) * 87, -36)
        tb:SetText(tabNames[i])
        tb:SetScript("OnClick", function() SelectTab(i) end)
        tabButtons[i] = tb

        local content = CreateFrame("Frame", nil, panel)
        content:SetPoint("TOPLEFT", 12, -64)
        content:SetPoint("BOTTOMRIGHT", -12, 12)
        content:Hide()
        tabContents[i] = content
    end
end

--- TAB 1: Overview (Status + Profile Switcher + Module Controls) ---
do
    local tab1 = tabContents[1]

    local ovBox = CreateFrame("Frame", nil, tab1)
    ovBox:SetPoint("TOPLEFT", 2, -2)
    ovBox:SetPoint("TOPRIGHT", -2, -2)
    ovBox:SetHeight(82)
    ApplyBackdrop(ovBox, 0.72, 0.25, 0.65, 0.90)

    local ovKeys = { "ovLine1", "ovLine2", "ovLine3", "ovLine4" }
    for idx, k in ipairs(ovKeys) do
        local fs = ovBox:CreateFontString(nil, "OVERLAY", "GameFontHighlightSmall")
        fs:SetPoint("TOPLEFT", 10, -8 - (idx - 1) * 17)
        fs:SetPoint("TOPRIGHT", -10, -8 - (idx - 1) * 17)
        fs:SetJustifyH("LEFT")
        UI[k] = fs
    end

    -- Profiles Switcher Box
    local profHdr = tab1:CreateFontString(nil, "OVERLAY", "GameFontNormal")
    profHdr:SetPoint("TOPLEFT", 4, -94)
    profHdr:SetText("Balancing Profiles (configs/modules/class_balancing/profiles/)")

    local profBox = CreateFrame("Frame", nil, tab1)
    profBox:SetPoint("TOPLEFT", 2, -112)
    profBox:SetPoint("TOPRIGHT", -2, -112)
    profBox:SetHeight(138)
    ApplyBackdrop(profBox, 0.72, 0.45, 0.55, 0.85)

    UI.profEmptyLbl = profBox:CreateFontString(nil, "OVERLAY", "GameFontDisableSmall")
    UI.profEmptyLbl:SetPoint("TOPLEFT", 10, -12)
    UI.profEmptyLbl:SetWidth(492)
    UI.profEmptyLbl:SetJustifyH("LEFT")
    UI.profEmptyLbl:SetText("No profiles found yet. Create .ini files in 'profiles/' or save live edits from the Spell Editor tab.")

    UI.profBtns = {}
    for i = 1, 9 do
        local col = (i - 1) % 3
        local row = math.floor((i - 1) / 3)
        local b = CreateFrame("Button", nil, profBox, "UIPanelButtonTemplate")
        b:SetSize(160, 22)
        b:SetPoint("TOPLEFT", 10 + col * 166, -10 - row * 28)
        b:Hide()
        UI.profBtns[i] = b
    end

    local bProfOff = CreateFrame("Button", nil, profBox, "UIPanelButtonTemplate")
    bProfOff:SetSize(160, 22)
    bProfOff:SetPoint("BOTTOMLEFT", 10, 10)
    bProfOff:SetText("Disable Active Profile")
    bProfOff:SetScript("OnClick", function() SendServerCmd(".cb profile off") end)

    local bProfList = CreateFrame("Button", nil, profBox, "UIPanelButtonTemplate")
    bProfList:SetSize(160, 22)
    bProfList:SetPoint("LEFT", bProfOff, "RIGHT", 6, 0)
    bProfList:SetText("Print Profiles in Chat")
    bProfList:SetScript("OnClick", function() SendServerCmd(".cb profile list") end)

    local bProfReload = CreateFrame("Button", nil, profBox, "UIPanelButtonTemplate")
    bProfReload:SetSize(160, 22)
    bProfReload:SetPoint("LEFT", bProfList, "RIGHT", 6, 0)
    bProfReload:SetText("Reload .ini Files")
    bProfReload:SetScript("OnClick", function() SendServerCmd(".cb reload") end)

    -- Live Module Switches
    local swHdr = tab1:CreateFontString(nil, "OVERLAY", "GameFontNormal")
    swHdr:SetPoint("TOPLEFT", 4, -262)
    swHdr:SetText("Server Module Options (Live RAM — Admin)")

    UI.btnModToggle = CreateFrame("Button", nil, tab1, "UIPanelButtonTemplate")
    UI.btnModToggle:SetSize(250, 24); UI.btnModToggle:SetPoint("TOPLEFT", 4, -280)
    UI.btnModToggle:SetScript("OnClick", function() SendServerCmd(".cb toggle") end)

    UI.btnProtectNPCs = CreateFrame("Button", nil, tab1, "UIPanelButtonTemplate")
    UI.btnProtectNPCs:SetSize(250, 24); UI.btnProtectNPCs:SetPoint("LEFT", UI.btnModToggle, "RIGHT", 8, 0)
    UI.btnProtectNPCs:SetScript("OnClick", function() SendServerCmd(".cb opt protectnpcs") end)

    UI.btnForcePlayers = CreateFrame("Button", nil, tab1, "UIPanelButtonTemplate")
    UI.btnForcePlayers:SetSize(250, 24); UI.btnForcePlayers:SetPoint("TOPLEFT", 4, -310)
    UI.btnForcePlayers:SetScript("OnClick", function() SendServerCmd(".cb opt forceplayersonly") end)

    UI.btnDebugLog = CreateFrame("Button", nil, tab1, "UIPanelButtonTemplate")
    UI.btnDebugLog:SetSize(250, 24); UI.btnDebugLog:SetPoint("LEFT", UI.btnForcePlayers, "RIGHT", 8, 0)
    UI.btnDebugLog:SetScript("OnClick", function() SendServerCmd(".cb opt debuglog") end)

    -- Quick Actions
    local actHdr = tab1:CreateFontString(nil, "OVERLAY", "GameFontNormal")
    actHdr:SetPoint("TOPLEFT", 4, -348)
    actHdr:SetText("Quick Actions")

    local bSync = CreateFrame("Button", nil, tab1, "UIPanelButtonTemplate")
    bSync:SetSize(166, 22); bSync:SetPoint("TOPLEFT", 4, -366); bSync:SetText("Resync With Server")
    bSync:SetScript("OnClick", function() SendServerCmd(".cb sync"); PrintMsg("Requested fresh sync.") end)

    local bExport = CreateFrame("Button", nil, tab1, "UIPanelButtonTemplate")
    bExport:SetSize(166, 22); bExport:SetPoint("LEFT", bSync, "RIGHT", 6, 0); bExport:SetText("Export Missing .ini")
    bExport:SetScript("OnClick", function() SendServerCmd(".cb export") end)

    local bReloadConf = CreateFrame("Button", nil, tab1, "UIPanelButtonTemplate")
    bReloadConf:SetSize(166, 22); bReloadConf:SetPoint("LEFT", bExport, "RIGHT", 6, 0); bReloadConf:SetText("Reload Server Config")
    bReloadConf:SetScript("OnClick", function() SendServerCmd(".reload config") end)

    local bClearLive = CreateFrame("Button", nil, tab1, "UIPanelButtonTemplate")
    bClearLive:SetSize(250, 22); bClearLive:SetPoint("TOPLEFT", 4, -396); bClearLive:SetText("Clear All Unsaved Live RAM Edits")
    bClearLive:SetScript("OnClick", function() SendServerCmd(".cb resetlive") end)

    local bGoEditor = CreateFrame("Button", nil, tab1, "UIPanelButtonTemplate")
    bGoEditor:SetSize(250, 22); bGoEditor:SetPoint("LEFT", bClearLive, "RIGHT", 8, 0); bGoEditor:SetText("Open Live Spell Editor...")
    bGoEditor:SetScript("OnClick", function() SelectTab(3) end)
end

--- TAB 2: Global Class-Wide Multipliers (All 10 Classes — Melee / Direct / DoT / Heal) ---
do
    local tab2 = tabContents[2]

    local cHdr = tab2:CreateFontString(nil, "OVERLAY", "GameFontNormal")
    cHdr:SetPoint("TOPLEFT", 4, -2)
    cHdr:SetText("Global Class Multipliers (Players, Playerbots & Pets Only — Never NPCs)")

    local colHdrs = {
        { x = 8,   t = "Class" },
        { x = 108, t = "Melee" },
        { x = 198, t = "Direct" },
        { x = 288, t = "DoT" },
        { x = 378, t = "Heal" },
    }
    for _, ch in ipairs(colHdrs) do
        local fs = tab2:CreateFontString(nil, "OVERLAY", "GameFontNormalSmall")
        fs:SetPoint("TOPLEFT", ch.x, -22)
        fs:SetText(ch.t)
    end

    UI.classBoxes = {}
    for idx, cm in ipairs(CLASS_LIST) do
        local yOff = -42 - (idx - 1) * 32
        local strip = tab2:CreateTexture(nil, "BACKGROUND")
        strip:SetPoint("TOPLEFT", 2, yOff + 6)
        strip:SetPoint("TOPRIGHT", -2, yOff + 6)
        strip:SetHeight(28)
        if (idx % 2) == 0 then strip:SetTexture(0.12, 0.16, 0.22, 0.34)
        else strip:SetTexture(0.08, 0.10, 0.14, 0.18) end

        local lbl = tab2:CreateFontString(nil, "OVERLAY", "GameFontHighlightSmall")
        lbl:SetPoint("TOPLEFT", 8, yOff)
        lbl:SetWidth(94)
        lbl:SetJustifyH("LEFT")
        lbl:SetText(cm.color .. cm.label .. "|r")

        UI.classBoxes[cm.id] = {}
        local stats = {
            { key = "melee",  x = 106 },
            { key = "direct", x = 196 },
            { key = "dot",    x = 286 },
            { key = "heal",   x = 376 },
        }
        for _, st in ipairs(stats) do
            local function SubmitOne()
                local v = ParseInputNumber(UI.classBoxes[cm.id][st.key], 0.05, 10.0, false)
                if v then SendServerCmd(string.format(".cb class %s %s %.2f", cm.cmd, st.key, v)) end
            end
            local eb = CreateNumericBox(tab2, "MCB_Cls_" .. cm.id .. "_" .. st.key, 44, 5, SubmitOne)
            eb:SetPoint("TOPLEFT", st.x, yOff + 4)
            UI.classBoxes[cm.id][st.key] = eb

            local bOk = CreateFrame("Button", nil, tab2, "UIPanelButtonTemplate")
            bOk:SetSize(34, 18)
            bOk:SetPoint("LEFT", eb, "RIGHT", 2, 0)
            bOk:SetText("Set")
            bOk:SetScript("OnClick", SubmitOne)
        end

        local bRst = CreateFrame("Button", nil, tab2, "UIPanelButtonTemplate")
        bRst:SetSize(48, 19)
        bRst:SetPoint("TOPRIGHT", -6, yOff + 4)
        bRst:SetText("Reset")
        bRst:SetScript("OnClick", function() SendServerCmd(".cb class " .. cm.cmd .. " reset") end)
    end

    local bRstAll = CreateFrame("Button", nil, tab2, "UIPanelButtonTemplate")
    bRstAll:SetSize(220, 22)
    bRstAll:SetPoint("TOPLEFT", 4, -372)
    bRstAll:SetText("Reset All Classes to 1.00x")
    bRstAll:SetScript("OnClick", function() SendServerCmd(".cb class all reset") end)

    local bClsReload = CreateFrame("Button", nil, tab2, "UIPanelButtonTemplate")
    bClsReload:SetSize(166, 22)
    bClsReload:SetPoint("TOPRIGHT", -4, -372)
    bClsReload:SetText("Restore .conf Defaults")
    bClsReload:SetScript("OnClick", function() SendServerCmd(".reload config") end)

    local clsNote = tab2:CreateFontString(nil, "OVERLAY", "GameFontDisableSmall")
    clsNote:SetPoint("TOPLEFT", 4, -404)
    clsNote:SetWidth(506)
    clsNote:SetJustifyH("LEFT")
    clsNote:SetText("Multipliers stack cleanly on top of individual spell/talent .ini edits and apply to Players, Playerbots, and Player-owned Pets/Totems/Guardians while keeping all NPCs untouched.")
end

--- TAB 3: Live RAM Spell Editor (Zero Alt-Tab Tweaking + Save to Profile) ---
do
    local tab3 = tabContents[3]

    local edHdr = tab3:CreateFontString(nil, "OVERLAY", "GameFontNormal")
    edHdr:SetPoint("TOPLEFT", 4, -2)
    edHdr:SetText("Live RAM Spell Editor (.cb set — Zero Alt-Tab Balancing)")

    local spBox = CreateFrame("Frame", nil, tab3)
    spBox:SetPoint("TOPLEFT", 2, -20)
    spBox:SetPoint("TOPRIGHT", -2, -20)
    spBox:SetHeight(62)
    ApplyBackdrop(spBox, 0.72, 0.25, 0.65, 0.90)

    local sidLbl = spBox:CreateFontString(nil, "OVERLAY", "GameFontHighlightSmall")
    sidLbl:SetPoint("TOPLEFT", 10, -14); sidLbl:SetText("Spell ID:")

    UI.edSpellIdBox = CreateNumericBox(spBox, "MCB_EdSpellId", 74, 7)
    UI.edSpellIdBox:SetPoint("LEFT", sidLbl, "RIGHT", 8, 0)

    local bUseLast = CreateFrame("Button", nil, spBox, "UIPanelButtonTemplate")
    bUseLast:SetSize(142, 21); bUseLast:SetPoint("LEFT", UI.edSpellIdBox, "RIGHT", 8, 0)
    bUseLast:SetText("Use Last Cast Spell")
    bUseLast:SetScript("OnClick", function()
        if MCB.lastCastId and MCB.lastCastId > 0 then
            UI.edSpellIdBox:SetText(tostring(MCB.lastCastId))
            RefreshPanelUI()
        else
            PrintMsg("Cast any spell first to capture its Spell ID automatically.")
        end
    end)

    local bEdInspect = CreateFrame("Button", nil, spBox, "UIPanelButtonTemplate")
    bEdInspect:SetSize(116, 21); bEdInspect:SetPoint("LEFT", bUseLast, "RIGHT", 6, 0)
    bEdInspect:SetText("Inspect Spell")
    bEdInspect:SetScript("OnClick", function()
        local sid = ParseInputNumber(UI.edSpellIdBox, 1, 999999, true)
        if sid then
            SendServerCmd(".cb inspect " .. tostring(sid))
            SelectTab(4)
        end
    end)

    local bEdResetSp = CreateFrame("Button", nil, spBox, "UIPanelButtonTemplate")
    bEdResetSp:SetSize(92, 21); bEdResetSp:SetPoint("LEFT", bEdInspect, "RIGHT", 6, 0)
    bEdResetSp:SetText("Reset Spell")
    bEdResetSp:SetScript("OnClick", function()
        local sid = ParseInputNumber(UI.edSpellIdBox, 1, 999999, true)
        if sid then SendServerCmd(".cb set " .. tostring(sid) .. " reset") end
    end)

    UI.edSpellPreview = spBox:CreateFontString(nil, "OVERLAY", "GameFontHighlightSmall")
    UI.edSpellPreview:SetPoint("TOPLEFT", 10, -40)
    UI.edSpellPreview:SetPoint("TOPRIGHT", -10, -40)
    UI.edSpellPreview:SetJustifyH("LEFT")

    -- Field Picker Grid (3 x 5 = 15 Fields)
    local fldHdr = tab3:CreateFontString(nil, "OVERLAY", "GameFontNormal")
    fldHdr:SetPoint("TOPLEFT", 4, -92)
    fldHdr:SetText("1. Choose Spell Field to Modify")

    UI.edKeyBtns = {}
    for idx, kd in ipairs(LIVE_EDIT_KEYS) do
        local col = (idx - 1) % 3
        local row = math.floor((idx - 1) / 3)
        local b = CreateFrame("Button", nil, tab3, "UIPanelButtonTemplate")
        b:SetSize(166, 22)
        b:SetPoint("TOPLEFT", 4 + col * 172, -110 - row * 25)
        b:SetText(kd.label)
        b:SetScript("OnClick", function()
            MCB.selectedKeyIdx = idx
            if UI.edExprBox then UI.edExprBox:SetText(kd.hint) end
            RefreshPanelUI()
        end)
        UI.edKeyBtns[idx] = { btn = b, def = kd }
    end

    -- Math Expression Input & Quick Multipliers
    local exHdr = tab3:CreateFontString(nil, "OVERLAY", "GameFontNormal")
    exHdr:SetPoint("TOPLEFT", 4, -244)
    exHdr:SetText("2. Enter Math Expression (+N, -N, *N, /N) & Apply Live")

    local exLbl = tab3:CreateFontString(nil, "OVERLAY", "GameFontHighlightSmall")
    exLbl:SetPoint("TOPLEFT", 6, -268); exLbl:SetText("Expression:")

    local function SubmitLiveEdit()
        local sid = ParseInputNumber(UI.edSpellIdBox, 1, 999999, true)
        local expr = string.gsub(UI.edExprBox:GetText() or "", "^%s*(.-)%s*$", "%1")
        local kd = LIVE_EDIT_KEYS[MCB.selectedKeyIdx] or LIVE_EDIT_KEYS[1]
        if not sid then PrintMsg("Enter a valid Spell ID or click 'Use Last Cast Spell'."); return end
        if expr == "" then PrintMsg("Enter a math expression (e.g. *1.25 or +0.15)."); return end
        SendServerCmd(string.format(".cb set %d %s %s", sid, kd.key, expr))
    end

    UI.edExprBox = CreateFrame("EditBox", "MCB_EdExprBox", tab3, "InputBoxTemplate")
    UI.edExprBox:SetSize(110, 20)
    UI.edExprBox:SetPoint("LEFT", exLbl, "RIGHT", 8, 0)
    UI.edExprBox:SetAutoFocus(false)
    UI.edExprBox:SetMaxLetters(16)
    UI.edExprBox:SetText("*1.25")
    UI.edExprBox:SetScript("OnEscapePressed", function(self) self:ClearFocus() end)
    UI.edExprBox:SetScript("OnEnterPressed", function(self) self:ClearFocus(); SubmitLiveEdit() end)

    local bApplyLive = CreateFrame("Button", nil, tab3, "UIPanelButtonTemplate")
    bApplyLive:SetSize(166, 22); bApplyLive:SetPoint("LEFT", UI.edExprBox, "RIGHT", 8, 0)
    bApplyLive:SetText("|cff40ff80Apply Live in RAM|r")
    bApplyLive:SetScript("OnClick", SubmitLiveEdit)

    local bPlayersOnly = CreateFrame("Button", nil, tab3, "UIPanelButtonTemplate")
    bPlayersOnly:SetSize(148, 22); bPlayersOnly:SetPoint("LEFT", bApplyLive, "RIGHT", 6, 0)
    bPlayersOnly:SetText("Mark PlayersOnly")
    bPlayersOnly:SetScript("OnClick", function()
        local sid = ParseInputNumber(UI.edSpellIdBox, 1, 999999, true)
        if sid then SendServerCmd(".cb set " .. tostring(sid) .. " PlayersOnly true") end
    end)

    -- Quick Expression Pills
    local quickExprs = { "*0.5", "*0.75", "*1.15", "*1.25", "*1.5", "*2.0", "+0.15", "+1" }
    for i, qe in ipairs(quickExprs) do
        local qb = CreateFrame("Button", nil, tab3, "UIPanelButtonTemplate")
        qb:SetSize(60, 20)
        qb:SetPoint("TOPLEFT", 4 + (i - 1) * 64, -294)
        qb:SetText(qe)
        qb:SetScript("OnClick", function() UI.edExprBox:SetText(qe) end)
    end

    -- Save Live RAM Edits to Profile Box
    local svBox = CreateFrame("Frame", nil, tab3)
    svBox:SetPoint("TOPLEFT", 2, -328)
    svBox:SetPoint("TOPRIGHT", -2, -328)
    svBox:SetHeight(76)
    ApplyBackdrop(svBox, 0.72, 0.85, 0.65, 0.20)

    local svHdr = svBox:CreateFontString(nil, "OVERLAY", "GameFontNormalSmall")
    svHdr:SetPoint("TOPLEFT", 10, -8)
    svHdr:SetText("Save Live RAM Edits to a Reusable Profile (.ini in profiles/)")

    local pnLbl = svBox:CreateFontString(nil, "OVERLAY", "GameFontHighlightSmall")
    pnLbl:SetPoint("TOPLEFT", 10, -34); pnLbl:SetText("Profile Name:")

    UI.svProfBox = CreateFrame("EditBox", "MCB_SaveProfBox", svBox, "InputBoxTemplate")
    UI.svProfBox:SetSize(166, 20); UI.svProfBox:SetPoint("LEFT", pnLbl, "RIGHT", 8, 0)
    UI.svProfBox:SetAutoFocus(false); UI.svProfBox:SetMaxLetters(28); UI.svProfBox:SetText("live_overrides")
    UI.svProfBox:SetScript("OnEscapePressed", function(self) self:ClearFocus() end)

    local bSaveProf = CreateFrame("Button", nil, svBox, "UIPanelButtonTemplate")
    bSaveProf:SetSize(128, 21); bSaveProf:SetPoint("LEFT", UI.svProfBox, "RIGHT", 8, 0)
    bSaveProf:SetText("Save to Profile")
    bSaveProf:SetScript("OnClick", function()
        local nm = string.gsub(UI.svProfBox:GetText() or "", "^%s*(.-)%s*$", "%1")
        if nm == "" then nm = "live_overrides" end
        SendServerCmd(".cb save " .. nm)
    end)

    local bClrAllLive = CreateFrame("Button", nil, svBox, "UIPanelButtonTemplate")
    bClrAllLive:SetSize(102, 21); bClrAllLive:SetPoint("LEFT", bSaveProf, "RIGHT", 6, 0)
    bClrAllLive:SetText("Clear Live")
    bClrAllLive:SetScript("OnClick", function() SendServerCmd(".cb resetlive") end)
end

--- TAB 4: Live Spell Inspector (.cb inspect) ---
do
    local tab4 = tabContents[4]

    local iHdr = tab4:CreateFontString(nil, "OVERLAY", "GameFontNormal")
    iHdr:SetPoint("TOPLEFT", 4, -2)
    iHdr:SetText("Server Spell Inspector (.cb inspect <SpellID>)")

    local iLbl = tab4:CreateFontString(nil, "OVERLAY", "GameFontHighlightSmall")
    iLbl:SetPoint("TOPLEFT", 4, -28); iLbl:SetText("Spell ID:")

    local function DoInspect()
        local sid = ParseInputNumber(UI.inspBox, 1, 999999, true)
        if sid then SendServerCmd(".cb inspect " .. tostring(sid)) end
    end
    UI.inspBox = CreateNumericBox(tab4, "MCB_InspBox", 80, 7, DoInspect)
    UI.inspBox:SetPoint("LEFT", iLbl, "RIGHT", 8, 0)

    local bInspRun = CreateFrame("Button", nil, tab4, "UIPanelButtonTemplate")
    bInspRun:SetSize(126, 21); bInspRun:SetPoint("LEFT", UI.inspBox, "RIGHT", 8, 0)
    bInspRun:SetText("Inspect Spell")
    bInspRun:SetScript("OnClick", DoInspect)

    local bInspLast = CreateFrame("Button", nil, tab4, "UIPanelButtonTemplate")
    bInspLast:SetSize(142, 21); bInspLast:SetPoint("LEFT", bInspRun, "RIGHT", 6, 0)
    bInspLast:SetText("Inspect Last Cast")
    bInspLast:SetScript("OnClick", function()
        if MCB.lastCastId and MCB.lastCastId > 0 then
            UI.inspBox:SetText(tostring(MCB.lastCastId))
            SendServerCmd(".cb inspect " .. tostring(MCB.lastCastId))
        else
            PrintMsg("Cast any spell first.")
        end
    end)

    local bInspEdit = CreateFrame("Button", nil, tab4, "UIPanelButtonTemplate")
    bInspEdit:SetSize(94, 21); bInspEdit:SetPoint("LEFT", bInspLast, "RIGHT", 6, 0)
    bInspEdit:SetText("Edit Spell")
    bInspEdit:SetScript("OnClick", function()
        if MCB.inspectSpell and MCB.inspectSpell > 0 then
            UI.edSpellIdBox:SetText(tostring(MCB.inspectSpell))
            SelectTab(3)
        end
    end)

    local inspOutBox = CreateFrame("Frame", nil, tab4)
    inspOutBox:SetPoint("TOPLEFT", 2, -56)
    inspOutBox:SetPoint("BOTTOMRIGHT", -2, 8)
    ApplyBackdrop(inspOutBox, 0.72, 0.25, 0.55, 0.80)

    UI.inspLines = {}
    for i = 1, 22 do
        local fs = inspOutBox:CreateFontString(nil, "OVERLAY", "GameFontHighlightSmall")
        fs:SetPoint("TOPLEFT", 10, -8 - (i - 1) * 17)
        fs:SetPoint("TOPRIGHT", -10, -8 - (i - 1) * 17)
        fs:SetJustifyH("LEFT")
        UI.inspLines[i] = fs
    end
end

--- TAB 5: Modified Spells Browser (Searchable, Hover Tooltip, Jump to Edit) ---
do
    local tab5 = tabContents[5]

    local mHdr = tab5:CreateFontString(nil, "OVERLAY", "GameFontNormal")
    mHdr:SetPoint("TOPLEFT", 4, -2)
    mHdr:SetText("Active Modified Spells Browser (Hover for Tooltip | Click to Edit)")

    local srLbl = tab5:CreateFontString(nil, "OVERLAY", "GameFontHighlightSmall")
    srLbl:SetPoint("TOPLEFT", 4, -26); srLbl:SetText("Filter:")

    UI.searchBox = CreateFrame("EditBox", "MCB_SearchBox", tab5, "InputBoxTemplate")
    UI.searchBox:SetSize(220, 20); UI.searchBox:SetPoint("LEFT", srLbl, "RIGHT", 8, 0)
    UI.searchBox:SetAutoFocus(false); UI.searchBox:SetMaxLetters(32)
    UI.searchBox:SetScript("OnEscapePressed", function(self) self:ClearFocus() end)
    UI.searchBox:SetScript("OnTextChanged", function(self)
        MCB.listSearch = string.lower(self:GetText() or "")
        MCB.listPage = 1
        RefreshModifiedListUI()
    end)

    local bPrev = CreateFrame("Button", nil, tab5, "UIPanelButtonTemplate")
    bPrev:SetSize(72, 20); bPrev:SetPoint("TOPRIGHT", -142, -22); bPrev:SetText("< Prev")
    bPrev:SetScript("OnClick", function() if MCB.listPage > 1 then MCB.listPage = MCB.listPage - 1; RefreshModifiedListUI() end end)

    UI.pageLbl = tab5:CreateFontString(nil, "OVERLAY", "GameFontHighlightSmall")
    UI.pageLbl:SetPoint("LEFT", bPrev, "RIGHT", 6, 0); UI.pageLbl:SetWidth(58); UI.pageLbl:SetJustifyH("CENTER")

    local bNext = CreateFrame("Button", nil, tab5, "UIPanelButtonTemplate")
    bNext:SetSize(72, 20); bNext:SetPoint("TOPRIGHT", -4, -22); bNext:SetText("Next >")
    bNext:SetScript("OnClick", function() MCB.listPage = MCB.listPage + 1; RefreshModifiedListUI() end)

    UI.modRows = {}
    for i = 1, 14 do
        local row = CreateFrame("Button", nil, tab5)
        row:SetSize(506, 25)
        row:SetPoint("TOPLEFT", 4, -52 - (i - 1) * 28)
        row:EnableMouse(true)

        local hl = row:CreateTexture(nil, "HIGHLIGHT")
        hl:SetAllPoints()
        hl:SetTexture("Interface\\QuestFrame\\UI-QuestTitleHighlight")
        hl:SetBlendMode("ADD")

        local icon = row:CreateTexture(nil, "ARTWORK")
        icon:SetSize(22, 22); icon:SetPoint("LEFT", 2, 0)
        row.icon = icon

        local txt = row:CreateFontString(nil, "OVERLAY", "GameFontHighlightSmall")
        txt:SetPoint("LEFT", icon, "RIGHT", 6, 0)
        txt:SetPoint("RIGHT", -4, 0)
        txt:SetJustifyH("LEFT")
        row.txt = txt

        row:SetScript("OnEnter", function(self)
            if self.spellId then
                GameTooltip:SetOwner(self, "ANCHOR_RIGHT")
                GameTooltip:SetHyperlink("spell:" .. tostring(self.spellId))
                AppendLinesBySpellId(GameTooltip, self.spellId)
                GameTooltip:Show()
            end
        end)
        row:SetScript("OnLeave", function() GameTooltip:Hide() end)
        row:SetScript("OnClick", function(self)
            if not self.spellId then return end
            if IsShiftKeyDown() then
                local link = GetSpellLink(self.spellId)
                if link then ChatEdit_InsertLink(link) end
            else
                UI.edSpellIdBox:SetText(tostring(self.spellId))
                SelectTab(3)
            end
        end)
        row:Hide()
        UI.modRows[i] = row
    end

    UI.modEmptyLbl = tab5:CreateFontString(nil, "OVERLAY", "GameFontDisableSmall")
    UI.modEmptyLbl:SetPoint("CENTER", 0, -10)
    UI.modEmptyLbl:SetText("No modified spells match this filter.")
end

RefreshModifiedListUI = function()
    local ids = {}
    for sid, lines in pairs(MCB.byId) do
        local nm = GetSpellInfo(sid) or ("Spell #" .. tostring(sid))
        local hay = string.lower(nm .. " " .. tostring(sid) .. " " .. table.concat(lines, " "))
        if MCB.listSearch == "" or string.find(hay, MCB.listSearch, 1, true) then
            table.insert(ids, { id = sid, name = nm, summary = lines[1] or "" })
        end
    end
    table.sort(ids, function(a, b)
        if a.name ~= b.name then return a.name < b.name end
        return a.id < b.id
    end)

    local perPage = 14
    local maxPages = math.max(1, math.ceil(#ids / perPage))
    if MCB.listPage > maxPages then MCB.listPage = maxPages end
    if UI.pageLbl then UI.pageLbl:SetText(tostring(MCB.listPage) .. " / " .. tostring(maxPages)) end

    if #ids == 0 then UI.modEmptyLbl:Show() else UI.modEmptyLbl:Hide() end

    local startIdx = (MCB.listPage - 1) * perPage
    for i = 1, perPage do
        local row = UI.modRows[i]
        local item = ids[startIdx + i]
        if item then
            local _, _, tex = GetSpellInfo(item.id)
            row.spellId = item.id
            row.icon:SetTexture(tex or "Interface\\Icons\\INV_Misc_QuestionMark")
            row.txt:SetText(string.format("|cff00ccff[%d]|r |cffffffff%s|r  |cff40ff80%s|r", item.id, item.name, item.summary))
            row:Show()
        else
            row.spellId = nil
            row:Hide()
        end
    end
end

--- TAB 6: Options ---
do
    local tab6 = tabContents[6]

    local oHdr = tab6:CreateFontString(nil, "OVERLAY", "GameFontNormal")
    oHdr:SetPoint("TOPLEFT", 4, -2)
    oHdr:SetText("Tooltip & Addon Options")

    local function CreateOptCB(yOff, label, dbKey, onToggle)
        local cb = CreateFrame("CheckButton", nil, tab6, "UICheckButtonTemplate")
        cb:SetSize(22, 22); cb:SetPoint("TOPLEFT", 2, yOff)
        local txt = cb:CreateFontString(nil, "OVERLAY", "GameFontHighlightSmall")
        txt:SetPoint("LEFT", cb, "RIGHT", 4, 0); txt:SetText(label)
        cb.dbKey = dbKey
        cb:SetScript("OnClick", function(self)
            local val = self:GetChecked() and true or false
            if ClassBalancingTooltipDB then ClassBalancingTooltipDB[dbKey] = val end
            if dbKey == "enabled" then MCB.enabled = val end
            if onToggle then onToggle(val) end
            if UI.blizzPanel and UI.blizzPanel:IsShown() and RefreshOptionsPanel then RefreshOptionsPanel() end
        end)
        return cb
    end

    UI.optCBs = {
        CreateOptCB(-24, "Show [Class Balancing] block on Spell, Talent, Glyph & Aura tooltips", "enabled"),
        CreateOptCB(-50, "Show [Class Balancing] block on Item & Trinket tooltips", "showItemTooltips"),
        CreateOptCB(-76, "Show Minimap button", "showMinimap", function(val)
            if MCB_MinimapButton then
                if val then MCB_MinimapButton:Show() else MCB_MinimapButton:Hide() end
            end
        end),
    }

    local bResetPos = CreateFrame("Button", nil, tab6, "UIPanelButtonTemplate")
    bResetPos:SetSize(220, 24); bResetPos:SetPoint("TOPLEFT", 4, -118); bResetPos:SetText("Reset Window Position")
    bResetPos:SetScript("OnClick", function()
        panel:ClearAllPoints(); panel:SetPoint("CENTER", UIParent, "CENTER", 0, 0)
        if ClassBalancingTooltipDB then ClassBalancingTooltipDB.panelPoint = { "CENTER", "UIParent", "CENTER", 0, 0 } end
        PrintMsg("Window position reset.")
    end)

    local cmdNote = tab6:CreateFontString(nil, "OVERLAY", "GameFontDisableSmall")
    cmdNote:SetPoint("TOPLEFT", 4, -156); cmdNote:SetWidth(506); cmdNote:SetJustifyH("LEFT")
    cmdNote:SetText("Slash commands: /cb (toggle panel) | /cb classes | /cb edit | /cb inspect <spellId> | /cb list | /cb options | /cb sync | /cb toggle | /cb minimap")
end

RefreshPanelUI = function()
    if MCB.synced then
        UI.panelSyncLabel:SetText("|cff40ff80Synced|r" .. (MCB.isAdmin and " |cffffd700(Admin)|r" or ""))
    else
        UI.panelSyncLabel:SetText("|cffffaa00Waiting sync...|r")
    end

    -- Tab 1: Overview
    UI.ovLine1:SetText(string.format("Server Module: %s  |  Active Profile: |cff66eeff%s|r",
        MCB.srvEnabled and "|cff40ff80ENABLED|r" or "|cffff4444DISABLED|r",
        (MCB.activeProfile ~= "" and MCB.activeProfile) or "None (Base .ini Only)"))
    UI.ovLine2:SetText(string.format("Modified Spells Synced: |cffffd700%d|r  |  Total Patched Fields: |cffffd700%d|r  |  Unsaved Live Edits: |cff40ff80%d|r",
        MCB.syncedCount or 0, MCB.patchedFields or 0, MCB.liveEditsCnt or 0))
    UI.ovLine3:SetText(string.format("NPC Protection Guard: %s  |  Force Players Only: %s  |  Debug Log: %s",
        MCB.protectNPCs and "|cff40ff80ON|r" or "OFF",
        MCB.forcePlayers and "|cffffd700ON|r" or "OFF",
        MCB.debugLog and "ON" or "OFF"))
    UI.ovLine4:SetText(string.format("Client Tooltips: %s  |  Last Cast Spell: |cffffffff%s|r",
        MCB.enabled and "|cff40ff80Enabled|r" or "|cffff4444Disabled|r",
        (MCB.lastCastId > 0) and (MCB.lastCastName .. " (" .. tostring(MCB.lastCastId) .. ")") or "None yet"))

    if #MCB.profiles == 0 then
        UI.profEmptyLbl:Show()
        for i = 1, 9 do UI.profBtns[i]:Hide() end
    else
        UI.profEmptyLbl:Hide()
        for i = 1, 9 do
            local pName = MCB.profiles[i]
            local btn = UI.profBtns[i]
            if pName then
                local isAct = (pName == MCB.activeProfile)
                btn:SetText(isAct and ("|cff40ff80* " .. pName .. "|r") or pName)
                btn:SetScript("OnClick", function() SendServerCmd(".cb profile " .. pName) end)
                btn:Show()
            else
                btn:Hide()
            end
        end
    end

    FormatToggleBtn(UI.btnModToggle,    "Module",            MCB.srvEnabled)
    FormatToggleBtn(UI.btnProtectNPCs,  "Protect NPCs",      MCB.protectNPCs)
    FormatToggleBtn(UI.btnForcePlayers, "Force Players Only",MCB.forcePlayers)
    FormatToggleBtn(UI.btnDebugLog,     "Debug Log",         MCB.debugLog)

    -- Tab 2: Classes
    for _, cm in ipairs(CLASS_LIST) do
        local d = MCB.classMults[cm.id]
        if d and UI.classBoxes[cm.id] then
            SyncEditBoxText(UI.classBoxes[cm.id].melee,  string.format("%.2f", d.melee  or 1.0))
            SyncEditBoxText(UI.classBoxes[cm.id].direct, string.format("%.2f", d.direct or 1.0))
            SyncEditBoxText(UI.classBoxes[cm.id].dot,    string.format("%.2f", d.dot    or 1.0))
            SyncEditBoxText(UI.classBoxes[cm.id].heal,   string.format("%.2f", d.heal   or 1.0))
        end
    end

    -- Tab 3: Spell Editor
    local sid = ParseInputNumber(UI.edSpellIdBox, 1, 999999, true)
    if sid then
        local nm, rk = GetSpellInfo(sid)
        UI.edSpellPreview:SetText("Selected Spell: |cff00ccff[" .. tostring(sid) .. "]|r |cffffffff" .. (nm or "Unknown Spell") .. ((rk and rk ~= "") and (" (" .. rk .. ")") or "") .. "|r")
    else
        UI.edSpellPreview:SetText("|cff888888Enter a Spell ID above or click 'Use Last Cast Spell'.|r")
    end
    for idx, entry in ipairs(UI.edKeyBtns) do
        if idx == MCB.selectedKeyIdx then entry.btn:SetText("|cff40ff80" .. entry.def.label .. "|r")
        else entry.btn:SetText(entry.def.label) end
    end

    -- Tab 4: Inspector
    if #MCB.inspectLines == 0 then
        UI.inspLines[1]:SetText("|cff888888Enter a Spell ID above and click 'Inspect Spell' (or 'Inspect Last Cast').|r")
        for i = 2, 22 do UI.inspLines[i]:SetText("") end
    else
        for i = 1, 22 do
            UI.inspLines[i]:SetText(MCB.inspectLines[i] or "")
        end
    end

    -- Tab 6: Options
    if ClassBalancingTooltipDB then
        for _, cb in ipairs(UI.optCBs) do cb:SetChecked(ClassBalancingTooltipDB[cb.dbKey] and true or false) end
    end
end

--------------------------------------------------------------------------------
-- 3. Draggable Minimap Button (135° default — clear of all 4 other addons)
--------------------------------------------------------------------------------

local minimapBtn = CreateFrame("Button", "MCB_MinimapButton", Minimap)
minimapBtn:SetSize(31, 31)
minimapBtn:SetFrameStrata("MEDIUM")
minimapBtn:SetFrameLevel(8)
minimapBtn:RegisterForClicks("LeftButtonUp", "RightButtonUp")
minimapBtn:RegisterForDrag("LeftButton")
minimapBtn:SetHighlightTexture("Interface\\Minimap\\UI-Minimap-ZoomButton-Highlight")

do
    local mmBg = minimapBtn:CreateTexture(nil, "BACKGROUND")
    mmBg:SetTexture("Interface\\Icons\\INV_Misc_Book_11")
    mmBg:SetSize(20, 20); mmBg:SetPoint("CENTER", 0, 1)

    local mmBorder = minimapBtn:CreateTexture(nil, "OVERLAY")
    mmBorder:SetTexture("Interface\\Minimap\\MiniMap-TrackingBorder")
    mmBorder:SetSize(52, 52); mmBorder:SetPoint("TOPLEFT", 0, 0)
end

UpdateMinimapPosition = function()
    local angle = math.rad((ClassBalancingTooltipDB and ClassBalancingTooltipDB.minimapAngle) or 135)
    minimapBtn:ClearAllPoints()
    minimapBtn:SetPoint("CENTER", Minimap, "CENTER", math.cos(angle) * 80, math.sin(angle) * 80)
end

minimapBtn:SetScript("OnDragStart", function(self)
    self:SetScript("OnUpdate", function()
        local mx, my = Minimap:GetCenter()
        local cx, cy = GetCursorPosition()
        local scale  = Minimap:GetEffectiveScale()
        if ClassBalancingTooltipDB then ClassBalancingTooltipDB.minimapAngle = math.deg(math.atan2(cy / scale - my, cx / scale - mx)) end
        UpdateMinimapPosition()
    end)
end)
minimapBtn:SetScript("OnDragStop", function(self) self:SetScript("OnUpdate", nil) end)

minimapBtn:SetScript("OnClick", function(self, button)
    if button == "RightButton" then
        SendServerCmd(".cb reload")
    else
        if panel:IsShown() then panel:Hide() else RefreshPanelUI(); SelectTab(activeTab); panel:Show() end
    end
end)

minimapBtn:SetScript("OnEnter", function(self)
    GameTooltip:SetOwner(self, "ANCHOR_LEFT")
    GameTooltip:AddLine("|cff00ccffClass Balancing|r  |cff888888v1.2.0|r")
    GameTooltip:AddLine("Module: " .. (MCB.srvEnabled and "|cff40ff80ENABLED|r" or "|cffff4444DISABLED|r"), 1, 1, 1)
    GameTooltip:AddLine("Synced Spells: |cffffd700" .. tostring(MCB.syncedCount) .. "|r  |  Profile: |cff66eeff" .. ((MCB.activeProfile ~= "" and MCB.activeProfile) or "None") .. "|r", 0.85, 0.95, 1.0)
    GameTooltip:AddLine(" ")
    GameTooltip:AddLine("|cff00ff00Left-Click:|r Open Control Panel (/cb)", 0.8, 0.8, 0.8)
    GameTooltip:AddLine("|cff00ff00Right-Click:|r Reload .ini Files (.cb reload)", 0.8, 0.8, 0.8)
    GameTooltip:Show()
end)
minimapBtn:SetScript("OnLeave", function() GameTooltip:Hide() end)

--------------------------------------------------------------------------------
-- 4. Event Handling & Protocol Parser (prefix "MCB")
--------------------------------------------------------------------------------

local frame = CreateFrame("Frame")
local syncTimer = nil

local function RefreshAll()
    if panel:IsShown() then RefreshPanelUI() end
    if activeTab == 5 and panel:IsShown() and RefreshModifiedListUI then RefreshModifiedListUI() end
    if UI.blizzPanel and UI.blizzPanel:IsShown() and RefreshOptionsPanel then RefreshOptionsPanel() end
end

frame:RegisterEvent("ADDON_LOADED")
frame:RegisterEvent("CHAT_MSG_ADDON")
frame:RegisterEvent("PLAYER_ENTERING_WORLD")
frame:RegisterEvent("UNIT_SPELLCAST_SENT")

frame:SetScript("OnEvent", function(self, event, arg1, arg2, arg3)
    if event == "ADDON_LOADED" and arg1 == ADDON_NAME then
        if type(ClassBalancingTooltipDB) ~= "table" then ClassBalancingTooltipDB = {} end
        for k, v in pairs(DEFAULT_DB) do if ClassBalancingTooltipDB[k] == nil then ClassBalancingTooltipDB[k] = v end end
        MCB.enabled = ClassBalancingTooltipDB.enabled and true or false
        if type(ClassBalancingTooltipDB.panelPoint) == "table" then
            local pp = ClassBalancingTooltipDB.panelPoint
            panel:ClearAllPoints()
            panel:SetPoint(pp[1] or "CENTER", UIParent, pp[3] or "CENTER", pp[4] or 0, pp[5] or 0)
        end
        UpdateMinimapPosition()
        if ClassBalancingTooltipDB.showMinimap then minimapBtn:Show() else minimapBtn:Hide() end
        SelectTab(1)
        if RefreshOptionsPanel then RefreshOptionsPanel() end

    elseif event == "PLAYER_ENTERING_WORLD" then
        syncTimer = 1.6
        self:SetScript("OnUpdate", function(f, elapsed)
            syncTimer = syncTimer - elapsed
            if syncTimer <= 0 then
                f:SetScript("OnUpdate", nil)
                SendServerCmd(".cb sync")
            end
        end)

    elseif event == "UNIT_SPELLCAST_SENT" and arg1 == "player" then
        local spName, spRank = arg2, arg3
        if spName and spName ~= "" then
            local link = GetSpellLink(spName, spRank)
            if link then
                local sid = tonumber(string.match(link, "spell:(%d+)"))
                if sid and sid > 0 then
                    MCB.lastCastId = sid
                    MCB.lastCastName = spName
                    if panel:IsShown() and activeTab == 1 then RefreshPanelUI() end
                end
            end
        end

    elseif event == "CHAT_MSG_ADDON" and arg1 == ADDON_PREFIX then
        local msg = arg2 or ""
        if msg == "CLEAR" then
            ResetTooltipData()
            RefreshAll()
        elseif string.sub(msg, 1, 2) == "B|" then
            local payload = string.sub(msg, 3)
            for entry in string.gmatch(payload, "[^^]+") do
                local sidStr, text = string.match(entry, "^(%d+)=(.+)$")
                if sidStr and text then AddModification(tonumber(sidStr), text) end
            end
        elseif string.sub(msg, 1, 4) == "END|" then
            MCB.synced = true
            MCB.syncedCount = tonumber(string.sub(msg, 5)) or 0
            RefreshAll()
        elseif string.sub(msg, 1, 6) == "STATE|" then
            local p = { strsplit("|", msg) }
            MCB.synced        = true
            MCB.srvEnabled    = (tonumber(p[2]) == 1)
            MCB.protectNPCs   = (tonumber(p[3]) == 1)
            MCB.forcePlayers  = (tonumber(p[4]) == 1)
            MCB.debugLog      = (tonumber(p[5]) == 1)
            MCB.isAdmin       = (tonumber(p[6]) == 1)
            MCB.patchedFields = tonumber(p[7]) or 0
            MCB.syncedCount   = tonumber(p[8]) or MCB.syncedCount
            MCB.liveEditsCnt  = tonumber(p[9]) or 0
            MCB.activeProfile = p[10] or ""
            RefreshAll()
        elseif string.sub(msg, 1, 9) == "PROFILES|" then
            MCB.profiles = {}
            local rest = string.sub(msg, 10)
            if rest ~= "" then
                for pname in string.gmatch(rest, "[^,]+") do table.insert(MCB.profiles, pname) end
            end
            RefreshAll()
        elseif string.sub(msg, 1, 8) == "CLSMULT|" then
            local p = { strsplit("|", msg) }
            local cid = tonumber(p[2])
            if cid and MCB.classMults[cid] then
                MCB.classMults[cid].melee  = tonumber(p[3]) or 1.0
                MCB.classMults[cid].direct = tonumber(p[4]) or 1.0
                MCB.classMults[cid].dot    = tonumber(p[5]) or 1.0
                MCB.classMults[cid].heal   = tonumber(p[6]) or 1.0
                RefreshAll()
            end
        elseif msg == "INSP|CLEAR" then
            MCB.inspectLines = {}
        elseif string.sub(msg, 1, 7) == "INSP|L|" then
            table.insert(MCB.inspectLines, string.sub(msg, 8))
        elseif string.sub(msg, 1, 9) == "INSP|END|" then
            local p = { strsplit("|", msg) }
            MCB.inspectSpell = tonumber(p[3]) or 0
            MCB.inspectName  = p[4] or ""
            RefreshAll()
        end
    end
end)

--------------------------------------------------------------------------------
-- 5. Blizzard Interface -> AddOns Options Panel (355px safe width)
--------------------------------------------------------------------------------

do
    local optPanel = CreateFrame("Frame", "MCB_InterfaceOptionsPanel", UIParent)
    optPanel.name = "Class Balancing"
    UI.blizzPanel = optPanel

    local optTitle = optPanel:CreateFontString(nil, "ARTWORK", "GameFontNormalLarge")
    optTitle:SetPoint("TOPLEFT", 16, -16)
    optTitle:SetText("|cff00ccffClass Balancing Tooltip|r  |cff888888v1.2.0|r")

    local optDesc = optPanel:CreateFontString(nil, "ARTWORK", "GameFontHighlightSmall")
    optDesc:SetPoint("TOPLEFT", optTitle, "BOTTOMLEFT", 0, -6)
    optDesc:SetWidth(355); optDesc:SetJustifyH("LEFT")
    optDesc:SetText("Companion UI & live tooltip addon for mod-class-balancing: displays server-side changes on Spell, Talent, Glyph, Aura & Item tooltips, plus live Class Multipliers, Profile Switcher, and RAM Spell Editor.")

    UI.bpStatus = optPanel:CreateFontString(nil, "ARTWORK", "GameFontHighlightSmall")
    UI.bpStatus:SetPoint("TOPLEFT", optDesc, "BOTTOMLEFT", 0, -10)
    UI.bpStatus:SetWidth(355); UI.bpStatus:SetJustifyH("LEFT")

    local bpOpenBtn = CreateFrame("Button", nil, optPanel, "UIPanelButtonTemplate")
    bpOpenBtn:SetSize(180, 22); bpOpenBtn:SetPoint("TOPLEFT", UI.bpStatus, "BOTTOMLEFT", 0, -10)
    bpOpenBtn:SetText("Open Control Panel (/cb)")
    bpOpenBtn:SetScript("OnClick", function()
        if InterfaceOptionsFrame and InterfaceOptionsFrame:IsShown() then InterfaceOptionsFrame:Hide() end
        RefreshPanelUI(); SelectTab(activeTab); panel:Show()
    end)

    local bpSyncBtn = CreateFrame("Button", nil, optPanel, "UIPanelButtonTemplate")
    bpSyncBtn:SetSize(145, 22); bpSyncBtn:SetPoint("LEFT", bpOpenBtn, "RIGHT", 8, 0)
    bpSyncBtn:SetText("Resync (.cb sync)")
    bpSyncBtn:SetScript("OnClick", function() SendServerCmd(".cb sync"); PrintMsg("Sync requested.") end)

    UI.bpEnableCB = CreateFrame("CheckButton", "MCB_OptEnableCB", optPanel, "UICheckButtonTemplate")
    UI.bpEnableCB:SetSize(22, 22); UI.bpEnableCB:SetPoint("TOPLEFT", bpOpenBtn, "BOTTOMLEFT", 0, -14)
    local l1 = UI.bpEnableCB:CreateFontString(nil, "ARTWORK", "GameFontHighlightSmall")
    l1:SetPoint("LEFT", UI.bpEnableCB, "RIGHT", 4, 0); l1:SetText("Show [Class Balancing] block on Spell/Talent/Glyph/Aura tooltips")
    UI.bpEnableCB:SetScript("OnClick", function(self)
        local v = self:GetChecked() and true or false
        MCB.enabled = v
        if ClassBalancingTooltipDB then ClassBalancingTooltipDB.enabled = v end
        RefreshAll()
    end)

    UI.bpItemCB = CreateFrame("CheckButton", "MCB_OptItemCB", optPanel, "UICheckButtonTemplate")
    UI.bpItemCB:SetSize(22, 22); UI.bpItemCB:SetPoint("TOPLEFT", UI.bpEnableCB, "BOTTOMLEFT", 0, -4)
    local l2 = UI.bpItemCB:CreateFontString(nil, "ARTWORK", "GameFontHighlightSmall")
    l2:SetPoint("LEFT", UI.bpItemCB, "RIGHT", 4, 0); l2:SetText("Show [Class Balancing] block on Item & Trinket tooltips")
    UI.bpItemCB:SetScript("OnClick", function(self)
        local v = self:GetChecked() and true or false
        if ClassBalancingTooltipDB then ClassBalancingTooltipDB.showItemTooltips = v end
        RefreshAll()
    end)

    UI.bpMinimapCB = CreateFrame("CheckButton", "MCB_OptMinimapCB", optPanel, "UICheckButtonTemplate")
    UI.bpMinimapCB:SetSize(22, 22); UI.bpMinimapCB:SetPoint("TOPLEFT", UI.bpItemCB, "BOTTOMLEFT", 0, -4)
    local l3 = UI.bpMinimapCB:CreateFontString(nil, "ARTWORK", "GameFontHighlightSmall")
    l3:SetPoint("LEFT", UI.bpMinimapCB, "RIGHT", 4, 0); l3:SetText("Show Minimap button")
    UI.bpMinimapCB:SetScript("OnClick", function(self)
        local v = self:GetChecked() and true or false
        if ClassBalancingTooltipDB then ClassBalancingTooltipDB.showMinimap = v end
        if v then minimapBtn:Show() else minimapBtn:Hide() end
        RefreshAll()
    end)

    RefreshOptionsPanel = function()
        UI.bpStatus:SetText(string.format("Synced Spells: |cffffd700%d|r  |  Profile: |cff66eeff%s|r\nTooltips: %s",
            MCB.syncedCount or 0, (MCB.activeProfile ~= "" and MCB.activeProfile) or "None",
            MCB.enabled and "|cff40ff80Enabled|r" or "|cffff4444Disabled|r"))
        UI.bpEnableCB:SetChecked(MCB.enabled)
        if ClassBalancingTooltipDB then
            UI.bpItemCB:SetChecked(ClassBalancingTooltipDB.showItemTooltips and true or false)
            UI.bpMinimapCB:SetChecked(ClassBalancingTooltipDB.showMinimap and true or false)
        end
    end

    optPanel:SetScript("OnShow", RefreshOptionsPanel)
    optPanel.refresh = RefreshOptionsPanel
    InterfaceOptions_AddCategory(optPanel)
end

--------------------------------------------------------------------------------
-- 6. Slash Commands (/cb)
--------------------------------------------------------------------------------

SLASH_CLASSBALANCING1 = "/cb"
SlashCmdList["CLASSBALANCING"] = function(msg)
    msg = string.lower(string.gsub(msg or "", "^%s*(.-)%s*$", "%1"))
    local cmd, arg = string.match(msg, "^(%S+)%s*(.*)$")
    cmd = cmd or ""

    if cmd == "" or cmd == "ui" or cmd == "overview" then
        if panel:IsShown() and cmd == "" then panel:Hide() else RefreshPanelUI(); SelectTab(1); panel:Show() end
    elseif cmd == "classes" or cmd == "class" then
        SelectTab(2); panel:Show()
    elseif cmd == "edit" or cmd == "editor" or cmd == "set" then
        SelectTab(3); panel:Show()
    elseif cmd == "inspect" then
        if arg and arg ~= "" then
            UI.inspBox:SetText(arg)
            SendServerCmd(".cb inspect " .. arg)
        end
        SelectTab(4); panel:Show()
    elseif cmd == "list" or cmd == "modified" then
        SelectTab(5); panel:Show()
    elseif cmd == "options" or cmd == "opt" then
        SelectTab(6); panel:Show()
    elseif cmd == "sync" then
        SendServerCmd(".cb sync"); PrintMsg("Sync requested from server.")
    elseif cmd == "toggle" then
        MCB.enabled = not MCB.enabled
        if ClassBalancingTooltipDB then ClassBalancingTooltipDB.enabled = MCB.enabled end
        RefreshAll()
        PrintMsg("Tooltips " .. (MCB.enabled and "|cff40ff80enabled|r." or "|cffff4444disabled|r."))
    elseif cmd == "minimap" then
        ClassBalancingTooltipDB.showMinimap = not ClassBalancingTooltipDB.showMinimap
        if ClassBalancingTooltipDB.showMinimap then minimapBtn:Show() else minimapBtn:Hide() end
        PrintMsg("Minimap button " .. (ClassBalancingTooltipDB.showMinimap and "shown." or "hidden."))
    else
        PrintMsg("Commands: /cb | classes | edit | inspect <spellId> | list | options | sync | toggle | minimap")
    end
end
