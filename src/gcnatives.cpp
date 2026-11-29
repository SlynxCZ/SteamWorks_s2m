/**
 * vim: set ts=4 sw=4 tw=99 noet:
 * =============================================================================
 * SteamWorks_s2m
 * Copyright (C) 2026 Michal "Slynx (˙·٠● S l y n x ●٠·˙)" Přikryl.
 * =============================================================================
 *
 * This program is free software; you can redistribute it and/or modify it under
 * the terms of the GNU General Public License, version 3.0, as published by the
 * Free Software Foundation.
 *
 * This program is distributed in the hope that it will be useful, but WITHOUT
 * ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS
 * FOR A PARTICULAR PURPOSE.  See the GNU General Public License for more
 * details.
 *
 * You should have received a copy of the GNU General Public License along with
 * this program.  If not, see <http://www.gnu.org/licenses/>.
 *
 * As a special exception, Michal "Slynx (˙·٠● S l y n x ●٠·˙)" Přikryl gives
 * you permission to link the code of this program (as well as its derivative
 * works) to "Counter-Strike 2," "Source 2," "Steam," and any Game MODs or
 * server software running on software by Valve Corporation. You must obey the
 * GNU General Public License in all respects for all other code used.
 *
 * Additionally, this exception applies to all derivative works unless
 * otherwise stated in LICENSE.txt.
 *
 * Authors:
 *   - Michal "Slynx (˙·٠● S l y n x ●٠·˙)" Přikryl
 *
 * Project: SteamWorks_s2m
 */

/*
 * SourcePawn natives for the game coordinator: SteamWorks_SendMessageToGC, and
 * messages the game reads as if the GC had sent them.
 */
#include "gc.h"

#include <algorithm>
#include <cstring>
#include <memory>
#include <vector>

#ifdef _WIN32
#undef SendMessage
#endif

using namespace SourcePawn;

namespace
{
    struct DeliveredCallback
    {
        PluginId owner;
        IPluginFunction* fn;
        cell_t value;
    };

    std::vector<std::shared_ptr<DeliveredCallback>> g_delivered;

    const char* Str(IPluginContext* pCtx, cell_t nAddr)
    {
        char* s = nullptr;
        return pCtx->LocalToString(nAddr, &s) == SP_ERROR_NONE && s ? s : "";
    }

    // SendMessageToGC(msgType, data, length)
    cell_t N_SendMessageToGC(IPluginContext* pCtx, const cell_t* pParams)
    {
        ISteamGameCoordinator* gc = g_pGCManager->GetGC();
        if (!gc)
            return k_EGCResultNotLoggedOn;
        return gc->SendMessage(static_cast<uint32>(pParams[1]), Str(pCtx, pParams[2]), static_cast<uint32>(pParams[3]));
    }

    std::function<void()> DeliveredFn(IPluginContext* pCtx, cell_t nCallback, cell_t nValue)
    {
        IPluginFunction* fn = nCallback && nCallback != -1 ? pCtx->GetFunctionById(static_cast<funcid_t>(nCallback)) : nullptr;
        if (!fn)
            return nullptr;
        auto entry = std::make_shared<DeliveredCallback>(DeliveredCallback{ g_pSource2ModNatives->GetScriptPlugin(pCtx), fn, nValue });
        g_delivered.push_back(entry);
        return [entry]()
        {
            std::erase(g_delivered, entry);
            if (entry->fn)
            {
                entry->fn->PushCell(entry->value);
                entry->fn->Execute(nullptr);
            }
        };
    }

    // InjectGCMessage(msgType, data, length, onDelivered, value)
    cell_t N_InjectGCMessage(IPluginContext* pCtx, const cell_t* pParams)
    {
        std::string data(Str(pCtx, pParams[2]), static_cast<size_t>(pParams[3]));
        return g_pGCManager->SendRaw(static_cast<uint32>(pParams[1]), std::move(data), DeliveredFn(pCtx, pParams[4], pParams[5]));
    }

    // InjectGCProtoMessage(msgId, body, length, onDelivered, value)
    cell_t N_InjectGCProtoMessage(IPluginContext* pCtx, const cell_t* pParams)
    {
        return g_pGCManager->Send(static_cast<uint32>(pParams[1]), Str(pCtx, pParams[2]), static_cast<size_t>(pParams[3]), DeliveredFn(pCtx, pParams[4], pParams[5]));
    }

    // GetGCMessage(buffer, maxlen): the message of the forward running now, bytes as they are.
    cell_t N_GetGCMessage(IPluginContext* pCtx, const cell_t* pParams)
    {
        const std::string* current = g_pGCManager->Current();
        char* out = nullptr;
        if (!current || pCtx->LocalToString(pParams[1], &out) != SP_ERROR_NONE || !out)
            return 0;
        const size_t length = (std::min)(current->size(), static_cast<size_t>(pParams[2]));
        std::memcpy(out, current->data(), length);
        return static_cast<cell_t>(length);
    }

    cell_t N_CanInjectGC(IPluginContext*, const cell_t*)
    {
        return g_pGCManager->CanSend();
    }

    cell_t N_HasGCSession(IPluginContext*, const cell_t*)
    {
        return g_pGCManager->HasSession();
    }

    const sp_nativeinfo_t g_natives[] = {
        { "SteamWorks_SendMessageToGC", N_SendMessageToGC },
        { "SteamWorks_InjectGCMessage", N_InjectGCMessage },
        { "SteamWorks_InjectGCProtoMessage", N_InjectGCProtoMessage },
        { "SteamWorks_GetGCMessage", N_GetGCMessage },
        { "SteamWorks_CanInjectGC", N_CanInjectGC },
        { "SteamWorks_HasGCSession", N_HasGCSession },
        { nullptr, nullptr },
    };
}

void RegisterGCNatives()
{
    g_pSource2ModNatives->AddNatives(g_natives);
}

void ForgetGCScript(PluginId nId)
{
    for (auto& entry : g_delivered)
    {
        if (entry->owner == nId)
            entry->fn = nullptr;
    }
}
