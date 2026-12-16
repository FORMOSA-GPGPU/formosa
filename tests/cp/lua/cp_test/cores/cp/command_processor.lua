-- SPDX-FileCopyrightText: 2026 CASLab, National Cheng Kung University
-- SPDX-License-Identifier: Apache-2.0

---@class cp_test.cores.cp.command_processor : cp_test.core
---@field private _native cp.CommandProcessor
---@field private _sc_module sc.Module
---@overload fun(name: string): cp_test.cores.cp.command_processor
local CommandProcessor = {
  isa = "rv64im",
  num_mem_ports = 1,
  has_ext_int = true,
  has_sw_int = true,
  has_timer_int = true,
  has_reset = false,
}
-- Build tools read capabilities without constructing a native model.
if xmake then
  function main() return CommandProcessor end
  return
end

local cp = require("cp")

function CommandProcessor:__index(key)
  if key == "ext_int" or key == "sw_int" or key == "timer_int" then return self._native[key] end
  return CommandProcessor[key]
end

---@param _ string Module name, consumed by lv.sc_module.wrap.
---@return cp_test.cores.cp.command_processor
function CommandProcessor.new(_)
  assert(cp and cp.CommandProcessor, "cp.CommandProcessor is not available in this lv build")
  local self = setmetatable({}, CommandProcessor --[[@as table]])
  self._native = cp.CommandProcessor("native", 0, {
    core_trace = false,
    rsp_enable = false,
    rsp_port = 0,
    rsp_trace = false,
  })
  return self
end

---@param entry integer
function CommandProcessor:boot(entry) self._native:set_pc(entry) end

function CommandProcessor:__newindex(key, value)
  if key == "clock" then
    self._native.clock = value
  elseif key == "mem_target" then
    self._native.target = value
  elseif key == "ext_int" or key == "sw_int" or key == "timer_int" then
    error(key .. " is a port; use " .. key .. "(signal)")
  elseif key == "reset_n" then
    -- This model has no reset input.
    return
  else
    rawset(self, key, value)
  end
end

setmetatable(CommandProcessor --[[@as table]], {
  __call = function(cls, ...) return cls.new(...) end,
})

return require("lv.sc_module").wrap(CommandProcessor)
