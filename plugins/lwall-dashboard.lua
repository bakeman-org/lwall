---@diagnostic disable: undefined-global
-- lwall-dashboard.lua: fancy fastfetch + btop style data wallpaper.
-- Static host facts are gathered like fastfetch (cached, refreshed slowly);
-- live CPU / memory / disk / net / proc data is sampled like btop each second.

local C = {
  bg1 = 0x070a0f, bg2 = 0x101623,
  panel = 0x121a26, panel2 = 0x0b1018,
  border = 0x27364a,
  fg = 0xdce6f2, dim = 0x7b8ba3, faint = 0x4a5a72,
  cyan = 0x4dd0e1, blue = 0x5b9cf8, purple = 0xb388f8,
  green = 0x7ee787, yellow = 0xf2cc60, orange = 0xff9f43,
  red = 0xff6b6b, pink = 0xff7eb3,
}

local function rd(p)
  local f = io.open(p, 'r')
  if not f then return '' end
  local s = f:read('*a')
  f:close()
  return s or ''
end

local function sh(cmd)
  local f = io.popen(cmd .. ' 2>/dev/null')
  if not f then return '' end
  local s = f:read('*a')
  f:close()
  return s or ''
end

local function trim(s)
  return (tostring(s):gsub('^%s+', ''):gsub('%s+$', ''))
end

local function basename(p)
  return p:match('[^/]+$') or p
end

local function fit(s, n)
  s = tostring(s)
  if #s > n then return s:sub(1, n - 1) .. '..' end
  return s
end

local function human_bytes(b)
  if b < 1024 then return string.format('%.0f B', b) end
  if b < 1048576 then return string.format('%.1f KiB', b / 1024) end
  if b < 1073741824 then return string.format('%.2f MiB', b / 1048576) end
  return string.format('%.2f GiB', b / 1073741824)
end

local function human_rate(b)
  if b < 1024 then return string.format('%.0f B/s', b) end
  if b < 1048576 then return string.format('%.1f K/s', b / 1024) end
  if b < 1073741824 then return string.format('%.1f M/s', b / 1048576) end
  return string.format('%.2f G/s', b / 1073741824)
end

-- ---------- fastfetch-style static facts ----------
local info = {}
local function collect_info()
  local osname = ''
  for line in rd('/etc/os-release'):gmatch('[^\n]+') do
    local v = line:match('^PRETTY_NAME=(.*)$')
    if v then osname = trim(v:gsub('^"', ''):gsub('"$', '')) end
  end
  info.os = osname ~= '' and osname or trim(sh('uname -s'))
  info.kernel = trim(rd('/proc/sys/kernel/osrelease'))
  info.arch = trim(sh('uname -m'))

  local cpuinfo = rd('/proc/cpuinfo')
  info.cpu = trim(cpuinfo:match('model name%s*:%s*([^\n]+)') or 'unknown CPU')
  info.freq = tonumber(cpuinfo:match('cpu MHz%s*:%s*([%d.]+)') or 0) or 0
  local n = 0
  for _ in cpuinfo:gmatch('processor%s*:%s*%d+') do n = n + 1 end
  info.ncpu = n > 0 and n or 1

  info.gpu = trim(sh("lspci 2>/dev/null | grep -iE 'vga|3d|display' | head -1 | cut -d: -f3-"))
  if info.gpu == '' then info.gpu = 'unknown' end

  info.shell = basename(os.getenv('SHELL') or 'sh')
  local sv = trim(sh(info.shell .. ' --version 2>/dev/null | head -1'))
  local ver = sv:match('%d+%.%d+%.%d+') or sv:match('%d+%.%d+') or ''
  if ver ~= '' then info.shell = info.shell .. ' ' .. ver end

  info.wm = trim(os.getenv('XDG_CURRENT_DESKTOP') or os.getenv('DESKTOP_SESSION') or '')
  if info.wm == '' then info.wm = trim(sh('wmctrl -m 2>/dev/null | head -1 | cut -d: -f2-')) end
  if info.wm == '' then info.wm = 'unknown' end

  local pkgs = trim(sh('dpkg --get-selections 2>/dev/null | wc -l'))
  if pkgs == '' or pkgs == '0' then pkgs = trim(sh('pacman -Q 2>/dev/null | wc -l')) end
  info.pkgs = pkgs ~= '' and pkgs or '?'
  info.term = os.getenv('TERM') or 'unknown'
end
collect_info()

-- ---------- btop-style live samplers ----------
local cpu_prev, cpu_cur, cpu_hist, load_hist = {}, {}, {}, {}
local mem = { total = 1, avail = 0, used = 0, cached = 0, swap_t = 0, swap_f = 0 }
local mounts = {}
local net_prev, net_cur, net_hist, tx_hist = nil, { rx = 0, tx = 0 }, {}, {}
local procs = {}

local function sample_cpu()
  local cur = {}
  for line in rd('/proc/stat'):gmatch('[^\n]+') do
    local name = line:match('^(cpu%d*)%s')
    if name then
      local t = {}
      for v in line:gmatch('%d+') do t[#t + 1] = tonumber(v) end
      local total, idle = 0, (t[4] or 0) + (t[5] or 0)
      for _, v in ipairs(t) do total = total + v end
      cur[#cur + 1] = { total = total, idle = idle }
    end
  end
  for i, c in ipairs(cur) do
    local p = cpu_prev[i]
    local u = 0
    if p and c.total > p.total then
      u = 1 - (c.idle - p.idle) / (c.total - p.total)
    end
    if u < 0 then u = 0 elseif u > 1 then u = 1 end
    cpu_cur[i] = u
  end
  cpu_prev = cur
  cpu_hist[#cpu_hist + 1] = cpu_cur[1] or 0
  if #cpu_hist > 120 then table.remove(cpu_hist, 1) end
end

local function sample_mem()
  local m = {}
  for k, v in rd('/proc/meminfo'):gmatch('([%w_]+):%s+(%d+)') do m[k] = tonumber(v) end
  mem.total = (m.MemTotal or 1) / 1048576
  mem.avail = (m.MemAvailable or m.MemFree or 0) / 1048576
  mem.cached = (m.Cached or 0) / 1048576
  mem.used = math.max(0, mem.total - mem.avail)
  mem.swap_t = (m.SwapTotal or 0) / 1048576
  mem.swap_f = (m.SwapFree or 0) / 1048576
end

local function sample_disk()
  local f = io.popen('df -k -P -x tmpfs -x devtmpfs -x squashfs -x overlay -x efivarfs 2>/dev/null')
  if not f then return end
  local _ = f:read('*l')
  mounts = {}
  for line in f:lines() do
    local used, cap, mnt = line:match('^%S+%s+%d+%s+(%d+)%s+%d+%s+(%d+)%%%s+(.+)$')
    if used and cap then
      mounts[#mounts + 1] = {
        mnt = trim(mnt), frac = tonumber(cap) / 100,
        used = tonumber(used) * 1024,
      }
    end
  end
  f:close()
  table.sort(mounts, function(a, b) return a.frac > b.frac end)
end

local function sample_net()
  local rx, tx = 0, 0
  for line in rd('/proc/net/dev'):gmatch('[^\n]+') do
    local name, rest = line:match('^%s*([%w@.]+):%s*(.+)$')
    if name and name ~= 'lo' and not name:match('^veth') and not name:match('^br%-') then
      local f = {}
      for v in rest:gmatch('%d+') do f[#f + 1] = tonumber(v) end
      rx = rx + (f[1] or 0)
      tx = tx + (f[9] or 0)
    end
  end
  if net_prev then
    net_cur.rx = math.max(0, rx - net_prev.rx)
    net_cur.tx = math.max(0, tx - net_prev.tx)
  end
  net_prev = { rx = rx, tx = tx }
  net_hist[#net_hist + 1] = net_cur.rx
  tx_hist[#tx_hist + 1] = net_cur.tx
  if #net_hist > 120 then table.remove(net_hist, 1) end
  if #tx_hist > 120 then table.remove(tx_hist, 1) end
end

local function sample_procs()
  local f = io.popen('ps -eo pcpu,pmem,comm --sort=-pcpu --no-headers 2>/dev/null | head -8')
  if not f then return end
  procs = {}
  for line in f:lines() do
    local cpu, pmem, comm = line:match('^%s*([%d.]+)%s+([%d.]+)%s+(.+)$')
    if cpu then
      procs[#procs + 1] = { cpu = tonumber(cpu), mem = tonumber(pmem), comm = trim(comm) }
    end
  end
  f:close()
end

local last_tick, tick_n = 0, 0
local function sample_all()
  local t = os.time()
  if t == last_tick then return end
  last_tick = t
  tick_n = tick_n + 1
  sample_cpu()
  sample_mem()
  sample_net()
  load_hist[#load_hist + 1] = tonumber(rd('/proc/loadavg'):match('([%d.]+)') or 0) or 0
  if #load_hist > 120 then table.remove(load_hist, 1) end
  if tick_n % 5 == 0 then
    sample_disk()
    sample_procs()
  end
end

local function uptime_str()
  local up = tonumber(rd('/proc/uptime'):match('([%d.]+)') or 0)
  local d = math.floor(up / 86400)
  local h = math.floor((up % 86400) / 3600)
  local m = math.floor((up % 3600) / 60)
  return string.format('%dd %dh %dm', d, h, m)
end

-- ---------- drawing helpers ----------
local S = 1
local function F(n) return math.max(9, math.floor(n * S + 0.5)) end

local function panel(x, y, w, h, accent)
  bw.roundbox(x, y, w, h, 12, C.border)
  bw.roundbox(x + 1, y + 1, w - 2, h - 2, 11, C.panel)
  if accent then bw.roundbox(x + 1, y + 1, math.min(w - 2, 68), 3, 1, accent) end
end

local function title(txt, x, y, color, w)
  bw.text(fit(txt, math.floor(w / 8)), x, y, color, F(13), true)
  bw.box(x, y + 6, math.min(w, #txt * 7.5 + 10), 1, C.border)
end

local function bullet_row(label, value, color, x, y, lw, vmax)
  bw.roundbox(x, y - 9, 6, 6, 1, color)
  bw.text(label, x + 14, y, C.dim, F(12), true)
  bw.text(fit(value, vmax), x + lw, y, color, F(12))
end

local function sparkline(hist, x, y, w, h, color, maxv)
  bw.roundbox(x, y, w, h, 3, C.panel2)
  local n = #hist
  if n < 2 then return end
  local mx = maxv or 0
  if not maxv then
    for _, v in ipairs(hist) do if v > mx then mx = v end end
    if mx <= 0 then mx = 1 end
  end
  local dx = w / 120
  local px, py = x, y + h - 2
  for i, v in ipairs(hist) do
    local xx = x + (i - 1) * dx
    local yy = y + h - 2 - (v / mx) * (h - 6)
    if yy < y + 2 then yy = y + 2 end
    bw.line(px, py, xx, yy, 1.5, color)
    px, py = xx, yy
  end
end

local function gauge(label, value_text, frac, x, y, w, color)
  bw.text(label, x, y, C.dim, F(11), true)
  bw.text(value_text, x + w - #value_text * 7, y, color, F(11))
  local gy = y + 7
  bw.roundbox(x, gy, w, F(12), 3, C.panel2)
  if frac > 0 then
    bw.roundbox(x, gy, math.max(math.floor(w * frac), 4), F(12), 3, color)
  end
end

local logo = {
  '██╗     ██╗    ██╗',
  '██║     ██║    ██║',
  '██║     ██║ █╗ ██║',
  '██║     ██║███╗██║',
  '███████╗╚███╔███╔╝',
  '╚══════╝ ╚══╝╚══╝ ',
}
local logo_colors = { C.cyan, C.blue, C.blue, C.purple, C.purple, C.pink }

local frame = 0
local last_info = 0

function on_frame()
  local W, H = bw.width, bw.height
  frame = frame + 1
  S = math.max(0.62, math.min(1.35, math.min(W / 1920, H / 1080)))

  local now = os.time()
  if now ~= last_tick then sample_all() end
  if now - last_info >= 60 then collect_info(); last_info = now end

  if W < 640 or H < 400 then
    bw.clear(C.bg1)
    bw.text('lwall: surface too small for dashboard', 20, 40, C.dim, F(14))
    return
  end

  bw.gradient(0, 0, W, H, C.bg1, C.bg2, true)
  local M = math.floor(22 * S) + 2
  local top_h = math.floor(54 * S)
  local gap = math.floor(14 * S)

  -- top bar with travelling accent and pulsing status dot
  bw.roundbox(M, M, W - 2 * M, top_h, 10, C.border)
  bw.roundbox(M + 1, M + 1, W - 2 * M - 2, top_h - 2, 9, C.panel)
  local sweep = (frame * 3) % math.max(1, W - 2 * M - 60)
  bw.gradient(M + 20 + sweep, M + top_h - 4, 44, 2, C.cyan, C.purple, false)
  bw.text('L W A L L  //  SYSTEM DASHBOARD', M + 20, M + top_h - 18, C.fg, F(16), true)
  local clock = os.date('%H:%M:%S')
  local cx = W - M - 20 - #clock * F(9)
  bw.circle(cx - 18, M + top_h - 23, 2.5 + math.sin(frame * 0.12) * 1.2, C.green)
  bw.text(clock, cx, M + top_h - 18, C.cyan, F(16), true)

  local body_y = M + top_h + gap
  local body_h = H - body_y - M
  local left_w = math.floor((W - 2 * M - gap) * 0.35)
  local right_x = M + left_w + gap
  local right_w = W - right_x - M
  if left_w < 260 or right_w < 320 then
    bw.text('lwall: increase surface size', M + 20, body_y + 30, C.dim, F(14))
    return
  end

  -- left column: logo + fastfetch info
  panel(M, body_y, left_w, body_h, C.cyan)
  local lf = math.max(11, math.min(F(26), math.floor(left_w / 20)))
  local lx = M + 20
  local ly = body_y + lf + 16
  for i, line in ipairs(logo) do
    bw.text(line, lx, ly + (i - 1) * (lf + 3), logo_colors[i], lf, true)
  end
  local sub_y = ly + 6 * (lf + 3) + 8
  bw.text('LUA-POWERED  //  LIVE SYSTEM DATA', lx, sub_y, C.dim, F(11))
  bw.box(lx, sub_y + 7, math.min(left_w - 40, 320), 1, C.border)
  bw.text(fit(info.cpu, math.floor((left_w - 40) / 7)), lx, sub_y + 28, C.faint, F(10))

  local vmax = math.max(12, math.floor((left_w - 40 - 104) / 7))
  local rows = {
    { 'OS',       info.os, C.cyan },
    { 'KERNEL',   info.kernel .. ' ' .. info.arch, C.fg },
    { 'UPTIME',   uptime_str(), C.green },
    { 'SHELL',    info.shell, C.yellow },
    { 'WM',       info.wm, C.purple },
    { 'CPU',      info.ncpu .. 'x @ ' .. string.format('%.2f GHz', info.freq / 1000), C.orange },
    { 'GPU',      info.gpu, C.pink },
    { 'MEMORY',   string.format('%.2f / %.2f GiB (%d%%)', mem.used, mem.total,
                   math.floor(mem.used / mem.total * 100 + 0.5)), C.blue },
    { 'SWAP',     string.format('%.2f / %.2f GiB', mem.swap_t - mem.swap_f, mem.swap_t), C.blue },
    { 'PACKAGES', info.pkgs, C.yellow },
    { 'DISPLAY',  W .. 'x' .. H .. '  ' .. (os.getenv('XDG_SESSION_TYPE') or ''), C.cyan },
    { 'TERMINAL', info.term, C.dim },
  }
  local pulse_h = F(92)
  local pulse_top = body_y + body_h - F(150)
  local iy = sub_y + 50
  local avail = math.max(F(26), pulse_top - iy - 14)
  local nrows = math.max(1, math.min(#rows, math.floor(avail / F(26))))
  local row_step = math.min(F(36), math.floor(avail / nrows))
  for i = 1, nrows do
    local r = rows[i]
    bullet_row(r[1], r[2], r[3], lx, iy + (i - 1) * row_step, 104, vmax)
  end

  bw.text('SYSTEM PULSE  //  LOAD / 120s', lx, pulse_top - F(12), C.dim, F(11), true)
  bw.roundbox(lx, pulse_top, left_w - 40, pulse_h, 6, C.panel2)
  local nbar = math.min(64, #load_hist)
  if nbar > 1 then
    local peak = 0.01
    for i = #load_hist - nbar + 1, #load_hist do
      if load_hist[i] > peak then peak = load_hist[i] end
    end
    local bw_ = (left_w - 56) / 64
    for i = 1, nbar do
      local v = load_hist[#load_hist - nbar + i] / peak
      local hh = math.max(4, v * (pulse_h - 12))
      local c = v > 0.8 and C.red or (v > 0.5 and C.yellow
                or (v > 0.25 and C.cyan or C.green))
      bw.box(lx + 8 + (i - 1) * bw_, pulse_top + pulse_h - 6 - hh,
             math.max(bw_ - 2, 1), hh, c)
    end
  end

  -- right column panels
  local cpu_h = math.floor(body_h * 0.38)
  local mid_h = math.floor(body_h * 0.26)
  local bot_h = body_h - cpu_h - mid_h - 2 * gap
  if bot_h < 90 then
    cpu_h = math.floor(body_h * 0.5)
    mid_h = math.floor(body_h * 0.28)
    bot_h = body_h - cpu_h - mid_h - 2 * gap
  end
  local half = math.floor((right_w - gap) / 2)
  local mid_y = body_y + cpu_h + gap
  local bot_y = mid_y + mid_h + gap

  -- CPU cores (btop-like two columns) + total sparkline
  panel(right_x, body_y, right_w, cpu_h, C.orange)
  title('CPU  //  ' .. info.cpu, right_x + 16, body_y + F(30), C.orange, right_w - 32)
  local total = cpu_cur[1] or 0
  bw.text(string.format('%3d%%', math.floor(total * 100)), right_x + right_w - 72,
          body_y + F(30), total > 0.8 and C.red or C.green, F(16), true)
  local chalf = (right_w - 44) / 2
  local cores = math.max(0, #cpu_cur - 1)
  local per_col = math.max(1, math.ceil(cores / 2))
  local core_step = math.max(F(24), math.min(F(34),
                      math.floor((cpu_h - F(110)) / per_col)))
  for i = 2, #cpu_cur do
    local core = i - 2
    local coli = core >= per_col and 1 or 0
    local rowi = core % per_col
    local bx = right_x + 16 + coli * (chalf + 12)
    local by = body_y + F(54) + rowi * core_step
    if by > body_y + cpu_h - F(46) then break end
    local u = cpu_cur[i] or 0
    local c = u > 0.8 and C.red or (u > 0.5 and C.yellow or C.green)
    bw.text(string.format('C%-2d', core), bx, by, C.dim, F(11))
    bw.bar(bx + 36, by - 9, chalf - 92, F(12), u, c, C.panel2)
    bw.text(string.format('%3d%%', math.floor(u * 100 + 0.5)), bx + chalf - 48, by, c, F(11))
  end
  bw.text('CPU LOAD / 120s', right_x + 16, body_y + cpu_h - F(42), C.dim, F(10))
  sparkline(cpu_hist, right_x + 16, body_y + cpu_h - F(36), right_w - 32, F(26), C.cyan, 1)

  -- memory panel
  local mx, my = right_x, mid_y
  panel(mx, my, half, mid_h, C.blue)
  title('MEMORY', mx + 16, my + F(30), C.blue, half - 32)
  local mf = mem.used / mem.total
  gauge('USED', string.format('%.2f / %.2f GiB', mem.used, mem.total), mf,
        mx + 16, my + F(62), half - 32, mf > 0.85 and C.red or C.blue)
  gauge('CACHED', human_bytes(mem.cached * 1048576), mem.cached / mem.total,
        mx + 16, my + F(104), half - 32, C.purple)
  local sf = mem.swap_t > 0 and (mem.swap_t - mem.swap_f) / mem.swap_t or 0
  gauge('SWAP', string.format('%.2f / %.2f GiB', mem.swap_t - mem.swap_f, mem.swap_t),
        sf, mx + 16, my + F(146), half - 32, C.yellow)

  -- disk panel
  local dx = mx + half + gap
  panel(dx, my, half, mid_h, C.green)
  title('DISKS', dx + 16, my + F(30), C.green, half - 32)
  for i = 1, math.min(#mounts, math.floor((mid_h - F(50)) / F(38))) do
    local m = mounts[i]
    local y = my + F(60) + (i - 1) * F(38)
    local c = m.frac > 0.85 and C.red or (m.frac > 0.6 and C.yellow or C.green)
    bw.text(fit(m.mnt, math.floor((half - 80) / 7)), dx + 16, y, C.fg, F(11))
    bw.text(string.format('%d%%', math.floor(m.frac * 100 + 0.5)), dx + half - 52, y, c, F(11))
    bw.bar(dx + 16, y + 6, half - 68, F(10), m.frac, c, C.panel2)
  end

  -- network panel
  local nx, ny = right_x, bot_y
  panel(nx, ny, half, bot_h, C.cyan)
  title('NETWORK', nx + 16, ny + F(30), C.cyan, half - 32)
  bw.text('RX ' .. human_rate(net_cur.rx), nx + 16, ny + F(58), C.green, F(12))
  bw.text('TX ' .. human_rate(net_cur.tx), nx + half / 2, ny + F(58), C.purple, F(12))
  local gh = math.max(F(18), math.floor((bot_h - F(104)) / 2))
  bw.text('RX / 120s', nx + 16, ny + F(68) + F(10), C.dim, F(9))
  sparkline(net_hist, nx + 16, ny + F(68) + F(16), half - 32, gh, C.green)
  bw.text('TX / 120s', nx + 16, ny + F(90) + gh, C.dim, F(9))
  sparkline(tx_hist, nx + 16, ny + F(96) + gh, half - 32, gh, C.purple)

  -- top processes panel
  local px = nx + half + gap
  panel(px, ny, half, bot_h, C.red)
  title('TOP PROCESSES', px + 16, ny + F(30), C.red, half - 32)
  for i = 1, math.min(#procs, math.floor((bot_h - F(48)) / F(23))) do
    local p = procs[i]
    local y = ny + F(54) + (i - 1) * F(23)
    local c = p.cpu > 50 and C.red or (p.cpu > 20 and C.yellow or C.green)
    bw.text(fit(p.comm, 16), px + 16, y, C.fg, F(11))
    bw.text(string.format('%4.1f%%', p.cpu), px + half - 100, y, c, F(11))
    bw.bar(px + 16, y + 5, half - 130, F(8), math.min(p.cpu / 100, 1), c, C.panel2)
  end
end
