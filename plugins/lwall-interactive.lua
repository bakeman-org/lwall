---@diagnostic disable: undefined-global
-- Generic interactive Lua wallpaper: mouse tracking, clickable button, key echo.
-- Run with: lwall -s plugins/lwall-interactive.lua -i

local clicks = 0
local lastkey = 'none'
local mx, my = 0, 0
local down = false

local BTN = { x = 24, y = 110, w = 240, h = 64 }

local function inside(x, y, r)
  return x >= r.x and x <= r.x + r.w and y >= r.y and y <= r.y + r.h
end

local function keyname(k)
  if k >= 0x41 and k <= 0x5a then return string.char(k) end
  if k >= 0x30 and k <= 0x39 then return string.char(k) end
  if k == 0xff08 then return 'BackSpace' end
  if k == 0xff0d then return 'Return' end
  if k == 0xff1b then return 'Escape' end
  if k == 0x20 then return 'Space' end
  return string.format('0x%x', k)
end

function on_input(e)
  mx, my = e.x, e.y
  if e.type == 'press' then
    down = true
    if e.button == 1 and inside(mx, my, BTN) then clicks = clicks + 1 end
  elseif e.type == 'release' then
    down = false
  elseif e.type == 'key_down' then
    lastkey = keyname(e.key)
  elseif e.type == 'scroll' then
    lastkey = e.dy > 0 and 'wheel down' or 'wheel up'
  end
end

function on_frame()
  local W, H = bw.width, bw.height
  bw.clear(0x0d1117)
  bw.gradient(0, 0, W, 6, 0x4dd0e1, 0xb388f8, false)

  bw.text('INTERACTIVE LUA WALLPAPER', 24, 52, 0xdce6f2, 22, true)
  bw.text('run with -i to enable input', 24, 80, 0x7b8ba3, 13)

  local hover = inside(mx, my, BTN)
  local bg = down and hover and 0x4dd0e1 or (hover and 0x1d2a3a or 0x14202c)
  local fg = down and hover and 0x071018 or 0x4dd0e1
  bw.roundbox(BTN.x, BTN.y, BTN.w, BTN.h, 8, bg)
  bw.line(BTN.x, BTN.y, BTN.x + BTN.w, BTN.y, 2, 0x4dd0e1)
  bw.text('CLICK ME', BTN.x + 28, BTN.y + 40, fg, 20, true)

  bw.text('clicks: ' .. clicks, 24, 210, 0x7ee787, 16)
  bw.text('mouse: ' .. math.floor(mx) .. ', ' .. math.floor(my), 24, 238, 0x7b8ba3, 14)
  bw.text('key:   ' .. lastkey, 24, 264, 0xf2cc60, 14)

  bw.circle(mx, my, down and 7 or 5, down and 0xff6b6b or 0x4dd0e1)
end
