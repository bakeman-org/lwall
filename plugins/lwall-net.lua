---@diagnostic disable: undefined-global
-- lwall-net.lua: per-interface rx/tx rates (100 Mbit scale) + rx history graph
local function rd(p)
  local f = io.open(p, 'r')
  if not f then return '' end
  local s = f:read('*a') f:close() return s
end
local FG, DIM = 0xc8c8c8, 0x707070
local GRN, CYN, YEL = 0x9ccc60, 0x60b0c0, 0xe0c060
local BG = 0x101014
local SCALE = 12500000 -- 100 Mbit full-scale bar
local function human(b)
  if b < 1024 then return string.format('%5.0f  B/s', b) end
  if b < 1048576 then return string.format('%5.1f KiB/s', b / 1024) end
  if b < 1073741824 then return string.format('%5.1f MiB/s', b / 1048576) end
  return string.format('%5.2f GiB/s', b / 1073741824)
end
local prev = {}
local rows, hist = {}, {}
local last_t = 0
local function sample()
  local t = os.time()
  local dt = t - last_t
  if dt < 1 then return end
  local ifs = {}
  for line in rd('/proc/net/dev'):gmatch('[^\n]+') do
    local name, rest = line:match('^%s*([%w@.]+):%s*(.+)$')
    if name and name ~= 'lo' and not name:match('^veth') then
      local f = {}
      for n in rest:gmatch('%d+') do f[#f + 1] = tonumber(n) end
      ifs[#ifs + 1] = {name = name, rx = f[1] or 0, tx = f[9] or 0}
    end
  end
  local rxs, txs = {}, {}
  for _, i in ipairs(ifs) do
    local p = prev[i.name]
    if p and dt > 0 then
      rxs[i.name] = math.max(0, (i.rx - p.rx) / dt)
      txs[i.name] = math.max(0, (i.tx - p.tx) / dt)
    end
    prev[i.name] = i
  end
  rows = {}
  for _, i in ipairs(ifs) do
    rows[#rows + 1] = {name = i.name, rx = rxs[i.name] or 0, tx = txs[i.name] or 0}
  end
  table.sort(rows, function(a, b) return a.rx + a.tx > b.rx + b.tx end)
  local tot = 0
  for _, r in ipairs(rows) do tot = tot + r.rx end
  hist[#hist + 1] = tot
  if #hist > 128 then table.remove(hist, 1) end
  last_t = t
end
function on_frame()
  local W, H = bw.width, bw.height
  bw.clear(BG)
  sample()
  bw.text('^net', 20, 20, YEL, 14, true)
  local nrow = math.min(#rows, math.floor((H - 150) / 30))
  local half = (W - 480) / 2
  for i = 1, nrow do
    local r = rows[i]
    local y = 46 + (i - 1) * 30
    bw.text(string.format('%-10s', r.name), 20, y, FG, 14)
    bw.text('rx ' .. human(r.rx), 140, y, GRN, 13)
    bw.bar(280, y + 2, half, 14, math.min(r.rx / SCALE, 1), GRN, BG)
    bw.text('tx ' .. human(r.tx), 300 + half, y, CYN, 13)
    bw.bar(420 + half, y + 2, half, 14, math.min(r.tx / SCALE, 1), CYN, BG)
  end
  -- total rx history graph at the bottom
  local gx, gy, gw, gh = 20, H - 100, W - 40, 80
  bw.text('rx total history (128s)', gx, gy - 18, DIM, 13)
  bw.box(gx, gy, gw, gh, 0x0c0c10)
  local mx = 1
  for _, v in ipairs(hist) do if v > mx then mx = v end end
  local n = #hist
  local cw = gw / 128
  for i, v in ipairs(hist) do
    local barh = math.max(v / mx * gh, 2)
    bw.box(gx + (i - 1 + (128 - n)) * cw, gy + gh - barh, math.max(cw - 1, 1),
           barh, GRN)
  end
end
