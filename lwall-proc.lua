---@diagnostic disable: undefined-global
-- lwall-proc.lua: top processes by CPU% + load/memory header
local function rd(p)
  local f = io.open(p, 'r')
  if not f then return '' end
  local s = f:read('*a') f:close() return s
end
local FG, DIM = 0xc8c8c8, 0x707070
local GRN, CYN, YEL, RED = 0x9ccc60, 0x60b0c0, 0xe0c060, 0xd04040
local BG = 0x101014
local procs = {}
local frames = 0
local function sample()
  local f = io.popen(
    'ps -eo pcpu,pmem,comm --sort=-pcpu --no-headers 2>/dev/null | head -12')
  if not f then return end
  procs = {}
  for line in f:lines() do
    local cpu, mem, comm = line:match('^%s*([%d.]+)%s+([%d.]+)%s+(.+)$')
    if cpu then
      procs[#procs + 1] = {cpu = tonumber(cpu), mem = tonumber(mem), comm = comm}
    end
  end
  f:close()
end
function on_frame()
  local W, H = bw.width, bw.height
  bw.clear(BG)
  frames = frames + 1
  if frames % 24 == 0 or frames == 1 then sample() end
  bw.text('^proc', 20, 20, RED, 14, true)
  -- header: load + mem used
  local la = tonumber(rd('/proc/loadavg'):match('([%d.]+)') or 0)
  local m = {}
  for k, v in rd('/proc/meminfo'):gmatch('([%w_]+):%s+(%d+)') do
    m[k] = tonumber(v) / 1048576
  end
  local used = (m.MemTotal or 1) - (m.MemAvailable or 0)
  bw.text(string.format('load %.2f    mem %5.2f / %5.2f GiB (%d%%)', la, used,
    m.MemTotal or 0, math.floor(used / (m.MemTotal or 1) * 100 + 0.5)),
    100, 20, FG, 14)
  local y0 = 56
  local n = math.min(#procs, math.floor((H - y0 - 20) / 28))
  for i = 1, n do
    local p = procs[i]
    local y = y0 + (i - 1) * 28
    local c = GRN
    if p.cpu >= 50 then c = RED elseif p.cpu >= 20 then c = YEL end
    bw.text(string.format('%-16s', p.comm:sub(1, 16)), 20, y, FG, 13)
    bw.text(string.format('%5.1f%%', p.cpu), 220, y, c, 13)
    bw.bar(290, y + 2, (W - 460) / 2, 14, math.min(p.cpu / 100, 1), c, BG)
    bw.text(string.format('%5.1f%% mem', p.mem), 320 + (W - 460) / 2, y, CYN, 13)
    bw.bar(470 + (W - 460) / 2, y + 2, (W - 460) / 2 - 20, 14,
           math.min(p.mem / 100, 1), CYN, BG)
  end
end
