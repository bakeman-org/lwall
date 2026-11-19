---@diagnostic disable: undefined-global
-- lwall-disk.lua: filesystem usage bars + disk IO read/write rates
local function rd(p)
  local f = io.open(p, 'r')
  if not f then return '' end
  local s = f:read('*a') f:close() return s
end
local FG, DIM = 0xc8c8c8, 0x707070
local GRN, YEL, RED, MAG = 0x9ccc60, 0xe0c060, 0xd04040, 0xc060c0
local BG = 0x101014
local mounts = {}
local io_prev = {}
local ios = {r = 0, w = 0}
local last_t, frames = 0, 0
local function human(b)
  if b < 1024 then return string.format('%5.0f  B/s', b) end
  if b < 1048576 then return string.format('%5.1f KiB/s', b / 1024) end
  if b < 1073741824 then return string.format('%5.1f MiB/s', b / 1048576) end
  return string.format('%5.2f GiB/s', b / 1073741824)
end
local function isdisk(name)
  return name:match('^sd[a-z]+$') or name:match('^nvme%d+n%d+$')
      or name:match('^vd[a-z]+$') or name:match('^hd[a-z]+$')
      or name:match('^mmcblk%d+$')
end
local function dfscan()
  local f = io.popen(
    'df -k -P -x tmpfs -x devtmpfs -x squashfs -x overlay -x efivarfs 2>/dev/null')
  if not f then return end
  f:read('*l') -- skip header
  mounts = {}
  for line in f:lines() do
    local cap, mnt = line:match('^%S+%s+%d+%s+%d+%s+%d+%s+(%d+)%%%s+(.+)$')
    if cap and mnt then
      mounts[#mounts + 1] = {mnt = mnt, frac = tonumber(cap) / 100}
    end
  end
  f:close()
end
local function iosample()
  local t = os.time()
  local dt = t - last_t
  if dt < 1 then return end
  local tr, tw = 0, 0
  for line in rd('/proc/diskstats'):gmatch('[^\n]+') do
    local name, rest = line:match('^%s*%d+%s+%d+%s+(%S+)%s+(.+)$')
    if name and isdisk(name) then
      local f = {}
      for n in rest:gmatch('%d+') do f[#f + 1] = tonumber(n) end
      -- fields after name: 3=sectors_read, 8=sectors_written (512B each)
      local sr, sw = f[3] or 0, f[8] or 0
      local p = io_prev[name]
      if p then
        tr = tr + math.max(0, (sr - p.sr) / dt * 512)
        tw = tw + math.max(0, (sw - p.sw) / dt * 512)
      end
      io_prev[name] = {sr = sr, sw = sw}
    end
  end
  ios.r, ios.w = tr, tw
  last_t = t
end
local function usage_color(f)
  if f >= 0.85 then return RED end
  if f >= 0.6 then return YEL end
  return GRN
end
function on_frame()
  local W, H = bw.width, bw.height
  bw.clear(BG)
  frames = frames + 1
  if frames % 12 == 0 then dfscan() end
  iosample()
  bw.text('^disk', 20, 20, MAG, 14, true)
  -- IO rates
  local y = 46
  bw.text('read  ' .. human(ios.r), 20, y, GRN, 13)
  bw.bar(220, y + 2, (W - 260) / 2 - 10, 14, math.min(ios.r / 209715200, 1), GRN, BG)
  bw.text('write ' .. human(ios.w), (W - 260) / 2 + 230, y, YEL, 13)
  bw.bar((W - 260) / 2 + 400, y + 2, (W - 260) / 2 - 200, 14,
         math.min(ios.w / 104857600, 1), YEL, BG)
  -- filesystem usage
  local n = math.min(#mounts, math.floor((H - 110) / 30))
  for i = 1, n do
    local m = mounts[i]
    y = 96 + (i - 1) * 30
    local c = usage_color(m.frac)
    bw.text(string.format('%-22s %5.1f%%', m.mnt, m.frac * 100), 20, y, FG, 13)
    bw.bar(300, y + 2, W - 340, 14, m.frac, c, BG)
  end
end
