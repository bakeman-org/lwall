---@diagnostic disable: undefined-global
-- lwall-clock.lua: big clock + date + uptime + battery + load sparkline
local function rd(p)
  local f = io.open(p, 'r')
  if not f then return '' end
  local s = f:read('*a') f:close() return s
end
local FG, DIM, YEL, GRN, RED = 0xc8c8c8, 0x707070, 0xe0c060, 0x9ccc60, 0xd04040
local BG = 0x101014
local hist = {}
local frames = 0
local function battery()
  for _, b in ipairs({'BAT0', 'BAT1', 'BAT'}) do
    local cap = rd('/sys/class/power_supply/' .. b .. '/capacity')
    if cap ~= '' then
      local st = rd('/sys/class/power_supply/' .. b .. '/status'):gsub('%s+$', '')
      return tonumber(cap:match('%d+')), st, b
    end
  end
end
function on_frame()
  local W, H = bw.width, bw.height
  bw.clear(BG)
  -- big clock, roughly centered (mono char ~0.6*size wide)
  local t = os.date('%H:%M:%S')
  local size = math.min(math.max(math.floor(H / 4), 32), 96)
  local x = W / 2 - #t * 0.6 * size / 2
  bw.text(t, x, H / 2 - size, FG, size, true)
  bw.text(os.date('%A  %Y-%m-%d'), W / 2 - 110, H / 2 - 8, YEL, 18)
  -- uptime
  local up = tonumber(rd('/proc/uptime'):match('([%d.]+)') or 0)
  local d = math.floor(up / 86400)
  local h = math.floor((up % 86400) / 3600)
  local m = math.floor((up % 3600) / 60)
  local upt = d > 0 and string.format('up %dd %dh %dm', d, h, m)
    or string.format('up %dh %dm', h, m)
  bw.text(upt, 20, 20, DIM, 14)
  -- battery
  local cap, st, name = battery()
  if cap then
    local c = GRN
    if cap <= 20 then c = RED elseif cap <= 40 then c = YEL end
    if st == 'Charging' then c = GRN end
    bw.text(string.format('%s %s %d%%', name, st, cap), W - 170, 20, c, 14)
    bw.bar(W - 170, 38, 150, 8, cap / 100, c, BG)
  else
    bw.text('AC power', W - 110, 20, DIM, 14)
  end
  -- load avg sparkline (sample ~1/s)
  frames = frames + 1
  if frames % 12 == 0 then
    local la = tonumber(rd('/proc/loadavg'):match('([%d.]+)') or 0)
    hist[#hist + 1] = la
    if #hist > 128 then table.remove(hist, 1) end
  end
  local gx, gy, gw, gh = 20, H - 110, W - 40, 90
  local la = hist[#hist] or 0
  bw.text(string.format('load %.2f', la), gx, gy - 18, DIM, 13)
  bw.box(gx, gy, gw, gh, 0x0c0c10)
  local mx = 1
  for _, v in ipairs(hist) do if v > mx then mx = v end end
  local n = #hist
  local cw = gw / 128
  for i, v in ipairs(hist) do
    local barh = math.max(v / mx * gh, 2)
    local c = GRN
    if v / mx > 0.75 then c = RED elseif v / mx > 0.45 then c = YEL end
    bw.box(gx + (i - 1 + (128 - n)) * cw, gy + gh - barh, math.max(cw - 1, 1),
           barh, c)
  end
end
