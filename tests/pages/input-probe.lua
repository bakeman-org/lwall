-- Emits received input events to stderr for automated verification.
local f = io.open('/tmp/lwall-input.log', 'a')
local function log(s) if f then f:write(s .. '\n'); f:flush() end end
log('PROBE START')
function on_input(e)
  log(string.format('EVENT %s x=%.1f y=%.1f button=%d', e.type, e.x, e.y, e.button))
end
function on_frame() bw.clear(0x0a0f1c) end
