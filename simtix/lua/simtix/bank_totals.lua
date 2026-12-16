-- SPDX-FileCopyrightText: 2026 CASLab, National Cheng Kung University
--
-- SPDX-License-Identifier: Apache-2.0

-- Statistics of a banked composite that total its banks' statistics.

local BankTotals = {}

--- Adds to `group` one integer formula per counter, the sum of the bank
--- statistic of that name over every bank.
---@param group stats.Group The composite's statistics.
---@param banks {stats: stats.Group}[]
---@param counters {[1]: string, [2]: string}[] Each counter's name and description.
---@return table<string, stats.Expr> totals The formulas, by name.
function BankTotals.add(group, banks, counters)
  local totals = {}
  for _, counter in ipairs(counters) do
    local name, description = counter[1], counter[2]
    local total = banks[1].stats:get(name)
    for i = 2, #banks do
      total = total + banks[i].stats:get(name)
    end
    totals[name] = group:add_integer_formula(name, description, total)
  end
  return totals
end

return BankTotals
