#include "lua/lua_event.hpp"

#include <optional>
#include <string_view>
#include <utility>

#include <sol/sol.hpp>

#include "lua/lua_global.hpp"
#include "monster.h"
#include "player.h"
#include "utils/log.hpp"

namespace devilution {

namespace lua {

namespace {

enum BuiltinLuaEventBit : uint32_t {
	EventBitMonsterDataLoaded = 1u << 0,
	EventBitUniqueMonsterDataLoaded = 1u << 1,
	EventBitItemDataLoaded = 1u << 2,
	EventBitUniqueItemDataLoaded = 1u << 3,
	EventBitStoreOpened = 1u << 4,
	EventBitOnMonsterTakeDamage = 1u << 5,
	EventBitOnPlayerGainExperience = 1u << 6,
	EventBitOnPlayerTakeDamage = 1u << 7,
	EventBitLoadModsComplete = 1u << 8,
	EventBitGameDrawComplete = 1u << 9,
	EventBitGameStart = 1u << 10,
};

uint32_t ActiveBuiltinEventsMask = 0;

uint32_t GetBuiltinEventBit(std::string_view name)
{
	if (name == "GameDrawComplete")
		return EventBitGameDrawComplete;
	if (name == "OnMonsterTakeDamage")
		return EventBitOnMonsterTakeDamage;
	if (name == "OnPlayerGainExperience")
		return EventBitOnPlayerGainExperience;
	if (name == "OnPlayerTakeDamage")
		return EventBitOnPlayerTakeDamage;
	if (name == "StoreOpened")
		return EventBitStoreOpened;
	if (name == "GameStart")
		return EventBitGameStart;
	if (name == "LoadModsComplete")
		return EventBitLoadModsComplete;
	if (name == "ItemDataLoaded")
		return EventBitItemDataLoaded;
	if (name == "UniqueItemDataLoaded")
		return EventBitUniqueItemDataLoaded;
	if (name == "MonsterDataLoaded")
		return EventBitMonsterDataLoaded;
	if (name == "UniqueMonsterDataLoaded")
		return EventBitUniqueMonsterDataLoaded;
	return 0;
}

} // namespace

void ResetLuaEventListenersMask()
{
	ActiveBuiltinEventsMask = 0;
}

void SetLuaEventListenerCount(std::string_view name, size_t count)
{
	const uint32_t bit = GetBuiltinEventBit(name);
	if (bit == 0)
		return;
	if (count > 0)
		ActiveBuiltinEventsMask |= bit;
	else
		ActiveBuiltinEventsMask &= ~bit;
}

template <typename... Args>
void CallLuaEvent(std::string_view name, Args &&...args)
{
	sol::table *events = GetLuaEvents();
	if (events == nullptr) {
		return;
	}

	const auto trigger = events->traverse_get<std::optional<sol::object>>(name, "trigger");
	if (!trigger.has_value() || !trigger->is<sol::protected_function>()) {
		LogError("events.{}.trigger is not a function", name);
		return;
	}
	const sol::protected_function fn = trigger->as<sol::protected_function>();
	SafeCallResult(fn(std::forward<Args>(args)...), /*optional=*/true);
}

template <typename T, typename... Args>
T CallLuaEventReturn(T defaultValue, std::string_view name, Args &&...args)
{
	sol::table *events = GetLuaEvents();
	if (events == nullptr) {
		return defaultValue;
	}

	const auto trigger = events->traverse_get<std::optional<sol::object>>(name, "trigger");
	if (!trigger.has_value() || !trigger->is<sol::protected_function>()) {
		return defaultValue;
	}
	const sol::protected_function fn = trigger->as<sol::protected_function>();
	sol::object result = SafeCallResult(fn(std::forward<Args>(args)...), /*optional=*/true);
	if (result.is<T>()) {
		return result.as<T>();
	}
	return defaultValue;
}

void MonsterDataLoaded()
{
	if ((ActiveBuiltinEventsMask & EventBitMonsterDataLoaded) == 0)
		return;
	CallLuaEvent("MonsterDataLoaded");
}
void UniqueMonsterDataLoaded()
{
	if ((ActiveBuiltinEventsMask & EventBitUniqueMonsterDataLoaded) == 0)
		return;
	CallLuaEvent("UniqueMonsterDataLoaded");
}
void ItemDataLoaded()
{
	if ((ActiveBuiltinEventsMask & EventBitItemDataLoaded) == 0)
		return;
	CallLuaEvent("ItemDataLoaded");
}
void UniqueItemDataLoaded()
{
	if ((ActiveBuiltinEventsMask & EventBitUniqueItemDataLoaded) == 0)
		return;
	CallLuaEvent("UniqueItemDataLoaded");
}

void StoreOpened(std::string_view name)
{
	if ((ActiveBuiltinEventsMask & EventBitStoreOpened) == 0)
		return;
	CallLuaEvent("StoreOpened", name);
}

void OnMonsterTakeDamage(const Monster *monster, int damage, int damageType)
{
	if ((ActiveBuiltinEventsMask & EventBitOnMonsterTakeDamage) == 0)
		return;
	CallLuaEvent("OnMonsterTakeDamage", monster, damage, damageType);
}

void OnPlayerGainExperience(const Player *player, uint32_t exp)
{
	if ((ActiveBuiltinEventsMask & EventBitOnPlayerGainExperience) == 0)
		return;
	CallLuaEvent("OnPlayerGainExperience", player, exp);
}
void OnPlayerTakeDamage(const Player *player, int damage, int damageType)
{
	if ((ActiveBuiltinEventsMask & EventBitOnPlayerTakeDamage) == 0)
		return;
	CallLuaEvent("OnPlayerTakeDamage", player, damage, damageType);
}

void LoadModsComplete()
{
	if ((ActiveBuiltinEventsMask & EventBitLoadModsComplete) == 0)
		return;
	CallLuaEvent("LoadModsComplete");
}
void GameDrawComplete()
{
	if ((ActiveBuiltinEventsMask & EventBitGameDrawComplete) == 0)
		return;
	CallLuaEvent("GameDrawComplete");
}
void GameStart()
{
	if ((ActiveBuiltinEventsMask & EventBitGameStart) == 0)
		return;
	CallLuaEvent("GameStart");
}

} // namespace lua

} // namespace devilution
