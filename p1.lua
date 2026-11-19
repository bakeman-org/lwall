---@diagnostic disable: undefined-global
-- lwall.lua: btop-style monitor plugin
local cpu_prev = {}
local function rd(p)
  local f = io.open(p, 'r')
  if not f then return '' end
  local s = f:read('*a') f:close() return s
end
local function cpuline(line)
  local t = {}
  for n in line:gmatch('%d+') do t[#t+1] = tonumber(n) end
  local idle = (t[4] or 0) + (t[5] or 0)
  local total = 0
  for _, v in ipairs(t) do total = total + v end
  return total, idle
end
local function cpu_usage()
  local cur = {}
  for line in rd('/proc/stat'):gmatch('[^\n]+') do
    local name = line:match('^(cpu%d*)%s')
    if name then
      local total, idle = cpuline(line)
      cur[#cur+1] = {name = name, total = total, idle = idle}
    end
  end
  local usage = {}
  for i, c in ipairs(cur) do
    local p = cpu_prev[i]
    if p and c.total > p.total then
      usage[i] = 1 - (c.idle - p.idle) / (c.total - p.total)
    else
      usage[i] = 0
    end
  end
  cpu_prev = cur
  return usage
end
local function meminfo()
  local m = {}
  for k, v in rd('/proc/meminfo'):gmatch('([%w_]+):%s+(%d+)') do
    m[k] = tonumber(v) / 1048576
  end
  return m
end
local function loadavg()
  local a = rd('/proc/loadavg'):match('([%d.]+)')
  return tonumber(a or 0)
end
local FG, DIM = 0xc8c8c8, 0x707070
local RED, GRN, YEL, CYN = 0xd04040, 0x9ccc60, 0xe0c060, 0x60b0c0
local BG = 0x101014
function on_frame()
  local W, H = bw.width, bw.height
  bw.clear(BG)
  local usage = cpu_usage()
  local m = meminfo()
  local la = loadavg()
  bw.text(os.date('%H:%M:%S'), W / 2 - 55, 20, FG, 20, true)
  bw.text('Load ' .. la, W - 200, 20, YEL, 14)
  bw.text('^cpu', 20, 20, RED, 14, true)
  local total = usage[1] or 0
  bw.text(string.format('CPU %3d%%', math.floor(total * 100)), 140, 46, FG, 16)
  bw.bar(300, 44, W - 520, 22, total, GRN, BG)
  local y0 = 80
  for i = 2, #usage do
    local y = y0 + (i - 2) * 26
    if y > H - 180 then break end
    bw.text(string.format('C%-2d', i - 2), 24, y, FG, 13)
    bw.bar(70, y, W - 200, 18, usage[i], GRN, BG)
    bw.text(string.format('%3d%%', math.floor(usage[i] * 100 + 0.5)), W - 120, y, FG, 13)
  end
  bw.text('^mem', 20, H - 160, RED, 14, true)
  bw.text(string.format('Used %6.2f GiB', m.MemTotal - m.MemAvailable), 24, H - 130, FG, 13)
  bw.bar(24, H - 108, W - 200, 18, 1 - m.MemAvailable / m.MemTotal, CYN, BG)
  bw.text(string.format('Avail %6.2f GiB (%d%%)', m.MemAvailable,
    math.floor(m.MemAvailable / m.MemTotal * 100 + 0.5)), 24, H - 70, FG, 13)
end
