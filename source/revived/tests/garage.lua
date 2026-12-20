-- Appended by the isolated harness; all inputs below are local synthetic data.
local clock, messages, points = 1000, {}, {}
local tested = create_garage(function(peer, text)
    messages[#messages + 1] = { peer = peer, text = text }
end, function(peer)
    local point = points[peer]
    if point then return point[1], point[2], point[3] end
end, function() return clock end)
local mechanic, runner, rival = { id = 1 }, { id = 2 }, { id = 3 }
local scenarios = 0
local function checked(condition) assert(condition); scenarios = scenarios + 1 end
local function act(player, text) tested.command(player, 'garage', text) end
local function last_has(text) return messages[#messages].text:find(text, 1, true) ~= nil end

act(mechanic, 'open')
checked(tested.state.shift == nil and last_has('position is unavailable'))
points[1], points[2], points[3] = {100, 200, 3}, {100, 200, 3}, {100, 200, 3}
act(mechanic, 'open')
act(rival, 'open')
checked(tested.state.shift.mechanic == 1 and tested.state.shift.id == 1 and last_has('already open'))
act(mechanic, 'claim 1')
checked(tested.state.shift.runner == nil and last_has('another player'))
points[2] = {131, 200, 3}
act(runner, 'claim 1')
checked(tested.state.shift.runner == nil and last_has('meet the mechanic'))
points[2] = {105, 200, 3}
act(runner, 'claim 1')
act(rival, 'claim 1')
checked(tested.state.shift.runner == 2 and last_has('already has a runner'))
act(rival, 'collect 1')
checked(not tested.state.shift.collected and last_has('assigned runner'))
act(runner, 'return 1')
checked(tested.state.shift ~= nil and last_has('collect the parts'))
points[2] = {129.99, 200, 3}
act(runner, 'collect 1')
checked(not tested.state.shift.collected and last_has('at least 30 metres'))
points[2] = {130, 200, 3}
act(runner, 'collect 1')
checked(tested.state.shift.collected and last_has('parts collected'))
points[2] = {105.01, 200, 3}
act(runner, 'return 1')
checked(tested.state.shift ~= nil and last_has('within five metres'))
points[2] = {105, 200, 3}
act(runner, 'return 1')
checked(tested.state.shift == nil and last_has('parts delivered for shift 1'))
act(runner, 'return 1')
checked(tested.state.shift == nil and last_has('no longer active'))
act(mechanic, 'open')
act(runner, 'claim 2')
tested.left(runner)
checked(tested.state.shift == nil and last_has('teammate left'))
act(mechanic, 'open')
act(runner, 'claim 3')
tested.joined(runner)
checked(tested.state.shift == nil)
act(mechanic, 'open')
act(runner, 'claim 4')
act(runner, 'return 1')
checked(tested.state.shift.id == 4 and not tested.state.shift.collected and last_has('no longer active'))
clock = clock + 300
act(runner, 'collect 4')
checked(tested.state.shift == nil and last_has('no longer active'))
act(mechanic, 'open')
act(rival, 'close 5')
checked(tested.state.shift ~= nil and last_has('only the mechanic'))
act(mechanic, 'close 5')
checked(tested.state.shift == nil and last_has('closed'))
act(mechanic, 'open')
local before = #messages
tested.left(mechanic)
checked(tested.state.shift == nil and #messages == before)
local count = #messages
tested.command(mechanic, 'unrelated', 'open')
checked(#messages == count and tested.state.shift == nil)
act(mechanic, 'open')
act(runner, 'claim 7')
points[2] = {math.huge, 200, 3}
act(runner, 'collect 7')
checked(not tested.state.shift.collected and last_has('position is unavailable'))
clock = clock + 300
tested.expire()
checked(tested.state.shift == nil and last_has('expired'))
local after = #messages
tested.expire()
checked(#messages == after)
assert(scenarios == 23)
