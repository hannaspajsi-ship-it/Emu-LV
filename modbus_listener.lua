#!/usr/bin/lua
-- ================================================================
--  Modbus RTU slave listener для платы CH32 (BQ25703A)
--  Принимает кадр аварии, отвечает эхом (квитирование), шлёт SMS.
--  Порт: /dev/com1 (RS485), 9600 8N1, через nixio.
-- ================================================================

local nixio = require("nixio")

-- ---------- НАСТРОЙКИ ----------
local PORT       = "/dev/com1"
local SLAVE_ID   = 0xA1
local PHONE      = "+7XXXXXXXXXX"          -- ВПИШИ свой номер
local SENDSMS    = "/etc/smscontrol/sendsms"
local LOGFILE    = "/home/service/modbus_log.txt"
local FRAME_LEN  = 8
local BYTE_TIMEOUT_MS = 100   -- макс пауза между байтами внутри кадра

-- ---------- БИТОВЫЕ ОПЕРАЦИИ (nixio.bit) ----------
local bit = nixio.bit

local function crc16(bytes, n)
  local crc = 0xFFFF
  for i = 1, n do
    crc = bit.bxor(crc, bytes[i])
    for _ = 1, 8 do
      if bit.band(crc, 1) == 1 then
        crc = bit.bxor(bit.rshift(crc, 1), 0xA001)
      else
        crc = bit.rshift(crc, 1)
      end
    end
  end
  return crc
end

-- ---------- ЛОГ ----------
local function logmsg(msg)
  local t = os.date("%Y-%m-%d %H:%M:%S")
  local line = t .. " " .. msg
  print(line)
  local f = io.open(LOGFILE, "a")
  if f then f:write(line .. "\n"); f:close() end
end

-- ---------- SMS ----------
local function send_sms(text)
  os.execute(string.format('%s %s "%s"', SENDSMS, PHONE, text))
  logmsg("SMS sent: " .. text)
end

-- ---------- НАСТРОЙКА ПОРТА ----------
os.execute("stty -F " .. PORT .. " 9600 cs8 -cstopb -parenb raw -echo")

local fd = nixio.open(PORT, "r+")
if not fd then
  logmsg("ERROR: cannot open " .. PORT)
  os.exit(1)
end
fd:setblocking(false)

logmsg("Modbus listener started on " .. PORT)

-- ---------- ЧТЕНИЕ ОДНОГО КАДРА ----------
local function read_frame()
  local buf = {}
  while #buf < FRAME_LEN do
    local timeout = (#buf == 0) and -1 or BYTE_TIMEOUT_MS
    local p = nixio.poll({{fd = fd, events = nixio.poll_flags("in")}}, timeout)
    if not p or p == 0 then
      break
    end
    local chunk = fd:read(FRAME_LEN - #buf)
    if chunk and #chunk > 0 then
      for i = 1, #chunk do
        buf[#buf + 1] = string.byte(chunk, i)
      end
    end
  end
  return buf
end

-- ---------- ГЛАВНЫЙ ЦИКЛ ----------
local last_val = -1

while true do
  local buf = read_frame()
  if #buf == FRAME_LEN and buf[1] == SLAVE_ID and buf[2] == 0x06 then
    local c = crc16(buf, 6)
    local lo, hi = c % 256, math.floor(c / 256)
    if buf[7] == lo and buf[8] == hi then
      local val = buf[5] * 256 + buf[6]
      -- всегда отвечаем эхом (квитирование)
      local reply = string.char(buf[1],buf[2],buf[3],buf[4],buf[5],buf[6],buf[7],buf[8])
      fd:write(reply)
      -- SMS только при СМЕНЕ статуса
      if val ~= last_val then
        if val == 1 then
          logmsg("ALARM: external power lost")
          send_sms("Avariya: propalo vneshnee pitanie")
        elseif val == 2 then
          logmsg("RECOVER: external power restored")
          send_sms("Pitanie vosstanovleno")
        end
        last_val = val
      end
    else
      logmsg(string.format("CRC mismatch: got %02X %02X calc %02X %02X", buf[7],buf[8],lo,hi))
    end
  end
end
