#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <limits>
#include <switch.h>

namespace krkrns::gamepad
{
enum Button : uint32_t
{
	Up = 1 << 0, Down = 1 << 1, Left = 1 << 2, Right = 1 << 3,
	A = 1 << 4, B = 1 << 5, X = 1 << 6, Y = 1 << 7,
	L = 1 << 8, R = 1 << 9, Plus = 1 << 10, Minus = 1 << 11,
	StickL = 1 << 12, StickR = 1 << 13, ZL = 1 << 14, ZR = 1 << 15,
};
using Buttons = uint32_t;
constexpr Buttons Directions = Up | Down | Left | Right;
constexpr Buttons Skip = ZR | StickL;
constexpr Buttons QuickLoad = ZL | StickR;

struct Stick
{
	float x = 0;
	float y = 0;
	float LengthSquared() const { return x * x + y * y; }
};

struct State
{
	Buttons buttons = 0;
	Stick left, right;
};

inline State Decode(u32 style, const HidNpadCommonState &sample)
{
	State state;
	const auto map = [&](u64 physical, Button button) {
		if (sample.buttons & physical) state.buttons |= button;
	};
	constexpr float scale = 1.0f / 32768;
	const auto &left = sample.analog_stick_l;
	const auto &right = sample.analog_stick_r;
	// The HID stick axes and button bits describe a vertically held Joy-Con.
	// Rotate both to the same right/bottom/top/left layout as a Pro Controller.
	if (style == HidNpadStyleTag_NpadJoyLeft)
	{
		state.left = {-left.y * scale, -left.x * scale};
		map(HidNpadButton_Down, A);
		map(HidNpadButton_Left, B);
		map(HidNpadButton_Right, X);
		map(HidNpadButton_Up, Y);
		map(HidNpadButton_LeftSL, L);
		map(HidNpadButton_LeftSR, R);
		map(HidNpadButton_StickL, StickL);
		map(HidNpadButton_Minus, Plus);
	}
	else if (style == HidNpadStyleTag_NpadJoyRight)
	{
		state.left = {right.y * scale, right.x * scale};
		map(HidNpadButton_X, A);
		map(HidNpadButton_A, B);
		map(HidNpadButton_Y, X);
		map(HidNpadButton_B, Y);
		map(HidNpadButton_RightSL, L);
		map(HidNpadButton_RightSR, R);
		map(HidNpadButton_StickR, StickL);
		map(HidNpadButton_Plus, Plus);
	}
	else
	{
		state.left = {left.x * scale, -left.y * scale};
		state.right = {right.x * scale, -right.y * scale};
		map(HidNpadButton_A, A);
		map(HidNpadButton_B, B);
		map(HidNpadButton_X, X);
		map(HidNpadButton_Y, Y);
		map(HidNpadButton_Left, Left);
		map(HidNpadButton_Right, Right);
		map(HidNpadButton_Up, Up);
		map(HidNpadButton_Down, Down);
		map(HidNpadButton_L, L);
		map(HidNpadButton_R, R);
		map(HidNpadButton_ZL, ZL);
		map(HidNpadButton_ZR, ZR);
		map(HidNpadButton_Plus, Plus);
		map(HidNpadButton_Minus, Minus);
		map(HidNpadButton_StickL, StickL);
		map(HidNpadButton_StickR, StickR);
	}
	return state;
}

constexpr float DeadZone = 0.23f;

inline Stick PointerVelocity(Stick stick)
{
	const float length = std::sqrt(stick.LengthSquared());
	if (length <= DeadZone) return {};
	const float tilt = (std::min(length, 1.0f) - DeadZone) / (1.0f - DeadZone);
	const float speed = tilt * (0.24f + 0.76f * tilt) / length;
	return {stick.x * speed, stick.y * speed};
}

struct SnapArea
{
	float left = 0, top = 0, right = 0, bottom = 0;

	float DistanceSquared(Stick tip) const
	{
		const float dx = std::max({left - tip.x, 0.0f, tip.x - right});
		const float dy = std::max({top - tip.y, 0.0f, tip.y - bottom});
		return dx * dx + dy * dy;
	}
};

struct SnapTarget
{
	const void *id = nullptr;
	SnapArea area;
	Stick center;
};

struct CursorSnap
{
	static constexpr float Margin = 9.0f; // window pixels at a 720-pixel short side
	static constexpr float NoMatch = std::numeric_limits<float>::infinity();

	SnapTarget held, suppressed;

	bool Advance(Stick intended, Stick velocity, float scale)
	{
		const float speed = velocity.LengthSquared();
		const float release = 15.0f * scale;
		const Stick away{intended.x - held.center.x, intended.y - held.center.y};
		if (held.id && (away.LengthSquared() >= release * release || speed > 0.64f * 0.64f))
		{
			suppressed = held;
			held = {};
		}
		const float margin = Margin * scale;
		if (suppressed.id && suppressed.area.DistanceSquared(intended) > margin * margin)
			suppressed = {};
		return speed <= 0.46f * 0.46f;
	}

	float Score(const SnapTarget &target, Stick intended, Stick velocity, float scale) const
	{
		if (target.id == suppressed.id) return NoMatch;
		const float edge = target.area.DistanceSquared(intended);
		const float margin = Margin * scale;
		if (edge > margin * margin) return NoMatch;
		const Stick toCenter{target.center.x - intended.x, target.center.y - intended.y};
		const float distance = toCenter.LengthSquared();
		const float maxWarp = 64.0f * scale;
		if (distance > maxWarp * maxWarp) return NoMatch;
		if (edge > 0 && toCenter.x * velocity.x + toCenter.y * velocity.y < 0)
			return NoMatch;
		// Favor the button under the tip. For overlapping candidates or a
		// gap between two buttons, prefer the smaller jump to a center.
		return edge > 0 ? maxWarp * maxWarp + edge * 4 + distance : distance;
	}

	void Capture(SnapTarget target, Stick &intended)
	{
		held = target;
		// Start the escape distance at the center, even when we acquired
		// the button sideways. Subsequent stick motion never uses the
		// displayed position as its starting point.
		intended = target.center;
	}

	void Follow(SnapTarget target, Stick &intended)
	{
		intended.x += target.center.x - held.center.x;
		intended.y += target.center.y - held.center.y;
		held = target;
	}
};

inline Buttons StickDirection(Stick stick, Buttons previous)
{
	// Separate press and release thresholds keep a held direction steady.
	const float x = std::abs(stick.x);
	const float y = std::abs(stick.y);
	if ((previous == Left && stick.x < -0.32f && x + 0.12f >= y) ||
		(previous == Right && stick.x > 0.32f && x + 0.12f >= y) ||
		(previous == Up && stick.y < -0.32f && y + 0.12f >= x) ||
		(previous == Down && stick.y > 0.32f && y + 0.12f >= x)) return previous;
	if (std::max(x, y) < 0.52f) return 0;
	if (x > y) return stick.x < 0 ? Left : Right;
	return stick.y < 0 ? Up : Down;
}

struct Repeat
{
	Buttons direction = 0;
	uint32_t due = 0;

	bool Update(Buttons next, uint32_t now, bool initial = false)
	{
		if (next != direction)
		{
			direction = next;
			due = now + 320;
			return direction && initial;
		}
		if (!direction || static_cast<int32_t>(now - due) < 0) return false;
		due = now + 115;
		return true;
	}
};

struct Edge
{
	Buttons buttons;
	bool disconnected;
};

class Reader
{
	struct Slot
	{
		u32 style = 0;
		u32 sides = 0;
		u64 sample = 0;
		Buttons held = 0, blocked = 0;
		bool leftNeutral = false, rightNeutral = false;
	};
	std::array<Slot, 9> slots{};
	Buttons combined = 0;

	static size_t Read(HidNpadIdType id, u32 &style, HidNpadCommonState *states, size_t count)
	{
		if (id == HidNpadIdType_Handheld)
		{
			style = HidNpadStyleTag_NpadHandheld;
			return hidGetNpadStatesHandheld(id, states, count);
		}
		const u32 available = hidGetNpadStyleSet(id);
		if (available & HidNpadStyleTag_NpadFullKey)
		{
			style = HidNpadStyleTag_NpadFullKey;
			return hidGetNpadStatesFullKey(id, states, count);
		}
		if (available & HidNpadStyleTag_NpadJoyDual)
		{
			style = HidNpadStyleTag_NpadJoyDual;
			return hidGetNpadStatesJoyDual(id, states, count);
		}
		if (available & HidNpadStyleTag_NpadJoyLeft)
		{
			style = HidNpadStyleTag_NpadJoyLeft;
			return hidGetNpadStatesJoyLeft(id, states, count);
		}
		if (available & HidNpadStyleTag_NpadJoyRight)
		{
			style = HidNpadStyleTag_NpadJoyRight;
			return hidGetNpadStatesJoyRight(id, states, count);
		}
		return 0;
	}

public:
	// Read the HID ring oldest-first so a complete tap between frames survives.
	// A new/reassigned slot starts from its current state and waits for release.
	template<class Emit>
	State Poll(Emit emit)
	{
		const auto update = [&](bool disconnected) {
			Buttons next = 0;
			for (const auto &slot : slots) next |= slot.held;
			if (combined == next) return;
			combined = next;
			emit(Edge{combined, disconnected});
		};
		State result;
		HidNpadCommonState samples[17]; // libnx returns newest first
		for (size_t i = 0; i < slots.size(); ++i)
		{
			const auto id = i == 8 ? HidNpadIdType_Handheld : static_cast<HidNpadIdType>(i);
			u32 style = 0;
			const size_t count = Read(id, style, samples, std::size(samples));
			auto &slot = slots[i];
			if (!count || !(samples[0].attributes & HidNpadAttribute_IsConnected))
			{
				const bool wasHeld = slot.held != 0;
				slot = {};
				if (wasHeld) update(true);
				continue;
			}
			const State latest = Decode(style, samples[0]);
			const u32 sides = samples[0].attributes &
				(HidNpadAttribute_IsLeftConnected | HidNpadAttribute_IsRightConnected);
			size_t pending = 0;
			bool reconnected = false;
			while (pending < count && samples[pending].sampling_number > slot.sample)
			{
				reconnected |= !(samples[pending].attributes & HidNpadAttribute_IsConnected);
				++pending;
			}
			if (slot.style != style || slot.sides != sides || samples[0].sampling_number < slot.sample || reconnected)
			{
				const bool wasHeld = slot.held != 0;
				slot = {};
				if (wasHeld) update(true);
				slot.style = style;
				slot.sides = sides;
				slot.blocked = latest.buttons;
			}
			else
			{
				for (size_t j = pending; j-- > 0;)
				{
					const auto &sample = samples[j];
					const Buttons physical = j == 0 ? latest.buttons : Decode(style, sample).buttons;
					slot.blocked &= physical;
					const Buttons held = physical & ~slot.blocked;
					if (slot.held != held) { slot.held = held; update(false); }
				}
			}
			slot.sample = samples[0].sampling_number;
			slot.leftNeutral |= latest.left.LengthSquared() <= DeadZone * DeadZone;
			slot.rightNeutral |= latest.right.LengthSquared() <= DeadZone * DeadZone;
			if (slot.leftNeutral && latest.left.LengthSquared() > result.left.LengthSquared())
				result.left = latest.left;
			if (slot.rightNeutral && latest.right.LengthSquared() > result.right.LengthSquared())
				result.right = latest.right;
		}
		result.buttons = combined;
		return result;
	}
};
}
