-- Original chat-only co-op parts runs. No inventory or economy integration.
local function create_garage(send_chat, get_position, get_time)
    local state = { shift = nil, next_id = 1 }
    local function tell(peer, text)
        send_chat(peer, 'garage | ' .. text)
    end
    local function expire()
        local shift = state.shift
        if shift and get_time() >= shift.expires then
            state.shift = nil
            tell(shift.mechanic, 'shift ' .. shift.id .. ' expired. open another when ready.')
            if shift.runner then tell(shift.runner, 'parts run ' .. shift.id .. ' expired.') end
        end
    end
    local function coordinates(peer)
        local x, y, z = get_position(peer)
        if type(x) ~= 'number' or type(y) ~= 'number' or type(z) ~= 'number' then return nil end
        for _, value in ipairs({ x, y, z }) do
            if type(value) ~= 'number' or value ~= value or math.abs(value) == math.huge then return nil end
        end
        return { x, y, z }
    end
    local function squared(a, b)
        return (a[1] - b[1]) ^ 2 + (a[2] - b[2]) ^ 2 + (a[3] - b[3]) ^ 2
    end
    local function command(player, name, args)
        if name ~= 'garage' then return end
        local peer = player.id
        if peer == nil then return end
        expire()
        local words = {}
        if type(args) == 'table' then
            for _, word in ipairs(args) do words[#words + 1] = tostring(word) end
        elseif type(args) == 'string' then
            for word in args:gmatch('%S+') do words[#words + 1] = word end
        end
        local action, id = words[1] or 'status', words[2]
        local shift = state.shift
        if action == 'open' and #words == 1 then
            if shift then return tell(peer, 'shift ' .. shift.id .. ' is already open.') end
            local point = coordinates(peer)
            if not point then return tell(peer, 'your position is unavailable. try again shortly.') end
            shift = { id = state.next_id, mechanic = peer, origin = point, expires = get_time() + 300, collected = false }
            state.next_id = state.next_id + 1
            state.shift = shift
            return tell(peer, 'shift ' .. shift.id .. ' open for five minutes. ask a friend to use /garage claim ' .. shift.id .. '.')
        elseif action == 'status' and #words <= 1 then
            if not shift then return tell(peer, 'no shift open. use /garage open at your garage.') end
            local activity = 'meet the mechanic and use /garage claim ' .. shift.id .. '.'
            if shift.runner then
                activity = shift.collected and 'parts collected. return to the garage.' or 'runner collecting parts.'
            end
            return tell(peer, 'shift ' .. shift.id .. ' is open. ' .. activity)
        elseif (action == 'claim' or action == 'collect' or action == 'return' or action == 'close') and #words == 2 then
            -- Compare the exact issued identifier. Never infer a job from a peer slot.
            if not shift or id ~= tostring(shift.id) then return tell(peer, 'that shift is no longer active. use /garage status.') end
            if action == 'close' then
                if peer ~= shift.mechanic then return tell(peer, 'only the mechanic can close this shift.') end
                state.shift = nil
                tell(peer, 'shift ' .. shift.id .. ' closed.')
                if shift.runner then tell(shift.runner, 'the mechanic closed shift ' .. shift.id .. '.') end
                return
            end
            if action == 'claim' then
                if peer == shift.mechanic then return tell(peer, 'ask another player to run the parts.') end
                if shift.runner then return tell(peer, 'this run already has a runner.') end
                local start = coordinates(peer)
                if not start or squared(start, shift.origin) > 25 then
                    return tell(peer, 'meet the mechanic within five metres of the garage first.')
                end
                shift.runner = peer
                tell(shift.mechanic, 'a runner claimed shift ' .. shift.id .. '.')
                return tell(peer, 'travel at least 30 metres from the garage, then use /garage collect ' .. shift.id .. '.')
            end
            if peer ~= shift.runner then return tell(peer, 'only the assigned runner can do that.') end
            local point = coordinates(peer)
            if not point then return tell(peer, 'your position is unavailable. try again shortly.') end
            if action == 'collect' then
                if shift.collected then return tell(peer, 'you already have the parts. head back.') end
                if squared(point, shift.origin) < 900 then return tell(peer, 'travel at least 30 metres from the garage first.') end
                shift.collected = true
                return tell(peer, 'parts collected. return within five metres and /garage return ' .. shift.id .. '.')
            end
            if not shift.collected then return tell(peer, 'collect the parts before returning.') end
            if squared(point, shift.origin) > 25 then return tell(peer, 'get within five metres of the garage first.') end
            state.shift = nil
            tell(peer, 'parts delivered. shift ' .. shift.id .. ' complete.')
            return tell(shift.mechanic, 'parts delivered for shift ' .. shift.id .. '.')
        end
        tell(peer, 'use /garage open, status, claim <id>, collect <id>, return <id>, or close <id>.')
    end
    local function disconnected(player)
        local shift = state.shift
        if shift and (shift.mechanic == player.id or shift.runner == player.id) then
            state.shift = nil
            local other = shift.runner
            if player.id == shift.runner then other = shift.mechanic end
            if other then tell(other, 'shift ' .. shift.id .. ' closed because your teammate left.') end
        end
    end
    -- A joined slot is a new participant, even if a leave event was missed.
    local function joined(player) disconnected(player) end
    return { command = command, left = disconnected, joined = joined, expire = expire, state = state }
end

local garage = create_garage(chat, position, now)
on('command', garage.command)
on('playerLeft', garage.left)
on('playerJoined', garage.joined)
setInterval(1000, garage.expire)
