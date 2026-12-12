local EXP_PER_TRAINING = 10
local EXP_PER_LEVEL = 100
local MAX_LEVEL = 10
local MAX_LEVEL_EXP = (MAX_LEVEL - 1) * EXP_PER_LEVEL

local rule = {}

function rule.level(exp)
    return math.min(exp // EXP_PER_LEVEL + 1, MAX_LEVEL)
end

function rule.train(exp)
    if exp >= MAX_LEVEL_EXP then return nil end
    return exp + EXP_PER_TRAINING
end

return rule
