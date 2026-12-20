-- Stavový řádek přes video z ESP32-CAM (mpv Lua skript)
-- Zobrazuje: hostname, IPv4 adresy ethernetu, signál WiFi ke kameře, fps, čas.

local OVERLAY_INTERVAL = 5     -- jak často se zjišťuje síť [s]
local FONT_SIZE = 22           -- velikost písma v souřadnicích OSD (výška 720)

local overlay = mp.create_osd_overlay("ass-events")
local net_text = ""
local fps = nil
local last_pos, last_time = nil, nil
-- MJPEG stream nemá časové značky; demuxer (lavf mpjpeg) dává každému snímku
-- 1/25 s, takže počet snímků = přírůstek time-pos * 25.
local ASSUMED_FPS = 25

local function cmd(c)
    local f = io.popen(c .. " 2>/dev/null")
    if not f then return "" end
    local out = f:read("*a") or ""
    f:close()
    return out
end

local function ass_escape(s)
    return (s:gsub("\\", "\\\\"):gsub("{", "\\{"):gsub("}", "\\}"))
end

local function update_net()
    local host = cmd("hostname"):gsub("%s+$", "")
    local lines = { host }

    -- IPv4 všech drátových rozhraní (e*, lan*, wan*)
    for line in cmd("ip -4 -o addr show"):gmatch("[^\n]+") do
        local ifname, addr = line:match("^%d+:%s+(%S+)%s+inet%s+(%S+)")
        if ifname and (ifname:match("^e") or ifname:match("^lan") or ifname:match("^wan")) then
            table.insert(lines, ifname .. ": " .. addr:gsub("/%d+$", ""))
        end
    end
    if #lines == 1 then table.insert(lines, "Ethernet: bez IP adresy") end

    -- signál WiFi ke kameře
    for ifname in cmd("ls /sys/class/net"):gmatch("%S+") do
        if cmd("test -d /sys/class/net/" .. ifname .. "/wireless && echo y"):match("y") then
            local link = cmd("/usr/sbin/iw dev " .. ifname .. " link")
            local sig = link:match("signal:%s*(%-?%d+)")
            if sig then
                table.insert(lines, "Kamera WiFi: " .. sig .. " dBm")
            else
                table.insert(lines, "Kamera WiFi: nepřipojeno")
            end
        end
    end
    for i, l in ipairs(lines) do lines[i] = ass_escape(l) end
    net_text = table.concat(lines, "\\N")
end

local function redraw()
    local pos = mp.get_property_number("time-pos")
    local now = mp.get_time()
    if pos and last_pos and now > last_time then
        fps = (pos - last_pos) * ASSUMED_FPS / (now - last_time)
        if fps < 0 then fps = nil end
    end
    last_pos, last_time = pos, now

    local extra = os.date("%d.%m.%Y %H:%M:%S")
    if fps then extra = extra .. string.format("\\N%.1f fps", fps) end

    overlay.res_x = 0
    overlay.res_y = 720
    overlay.data = string.format(
        "{\\an7\\fs%d\\bord2\\shad0\\1c&HFFFFFF&\\3c&H000000&\\1a&H20&}%s\\N%s",
        FONT_SIZE, net_text, extra)
    overlay:update()
end

update_net()
mp.add_periodic_timer(OVERLAY_INTERVAL, update_net)
mp.add_periodic_timer(1, redraw)
