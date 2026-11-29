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

#include "plugin.h"
#include "version_gen.h"
#include "gc.h"

#include <algorithm>
#include <cstring>

SteamWorksPlugin g_Plugin;
SOURCE2MOD_EXPOSE(g_Plugin);

namespace
{
    // A forward fired only when somebody listens: finding one is a map lookup.
    template <typename... A>
    void Fire(const char* pszName, A&&... args)
    {
        ISource2ModScriptForward* forward = g_pSource2ModNatives->FindScriptForward(pszName);
        if (forward && forward->GetFunctionCount() > 0)
            forward->Call<void>(std::forward<A>(args)...);
    }
}

bool SteamWorksPlugin::Load(ISource2ModAPI* api, char* pszError, size_t nMaxlen, bool bLate)
{
    SOURCE2MOD_SAVEVARS();

    if (!g_pSource2ModNatives || !g_pSource2ModHooks || !g_pSource2ModClients)
    {
        if (pszError && nMaxlen)
            g_pSource2ModAPI->Format(pszError, nMaxlen, "the core is missing an interface this plugin needs (natives, hooks, clients): update Source2Mod");
        return false;
    }

    api->AddListener(this);

    g_pSource2ModHooks->Hook(HookPoint::GameServerSteamAPIActivated, HookTarget::All(), { this, &SteamWorksPlugin::OnActivated }, true);
    g_pSource2ModHooks->Hook(HookPoint::GameServerSteamAPIDeactivated, HookTarget::All(), { this, &SteamWorksPlugin::OnDeactivated });

    g_pGCManager = new GCManager();
    if (!g_pGCManager->Init(pszError, nMaxlen))
    {
        delete g_pGCManager;
        g_pGCManager = nullptr;
        return false;
    }

    // The game's GC client reads in the same place; the system goes with the plugin.
    const Source2ModGameSystemId gameSystem = g_pSource2ModGameSystems->Create("SteamWorks");
    g_pSource2ModGameSystems->Hook<EventGameFrameBoundary_t>(gameSystem, [](const EventGameFrameBoundary_t*) { g_pGCManager->OnFrame(); });
    g_pSource2ModGameSystems->Register(gameSystem);

    m_pfnLogOnAnonymous = g_pSource2ModFunctions->Find("ISteamGameServer::LogOnAnonymous");
    m_pfnWasRestartRequested = g_pSource2ModFunctions->Find("ISteamGameServer::WasRestartRequested");

    RegisterSteamWorksNatives();
    RegisterHTTPNatives();
    RegisterUGCNatives();
    RegisterGeneratedNatives();
    RegisterGCNatives();
    g_pSource2ModNatives->RegisterLibrary("SteamWorks");

    // Loaded into a running server: the activation is not coming again.
    if (SteamGameServer())
        RegisterCallbacks();

    return true;
}

bool SteamWorksPlugin::Unload(char* pszError, size_t nMaxlen)
{
    UnregisterCallbacks();
    m_listeners.clear();
    delete g_pGCManager;
    g_pGCManager = nullptr;
    return true;
}

void* SteamWorksPlugin::OnSource2ModQuery(const char* pszIface, int* pRet)
{
    if (!pszIface)
        return nullptr;

    if (!strcmp(pszIface, STEAMWORKS_INTERFACE_VERSION))
    {
        if (pRet) *pRet = SOURCE2MOD_IFACE_OK;
        return static_cast<ISteamWorks*>(this);
    }

    if (pRet) *pRet = SOURCE2MOD_IFACE_FAILED;
    return nullptr;
}

void SteamWorksPlugin::OnPluginUnload(PluginId nId, const char* pszName)
{
    ForgetScript(nId);
    ForgetGeneratedCalls(nId);
}

HookReturn<void> SteamWorksPlugin::LogOnAnonymousPre(FunctionContext& ctx, bool bPost)
{
    ISource2ModScriptForward* forward = g_pSource2ModNatives->FindScriptForward("SteamWorks_TokenRequested");
    if (!forward || forward->GetFunctionCount() <= 0)
        return Action::Ignore;

    char token[256] = "";
    forward->Call<void>(token, static_cast<int>(sizeof(token)));
    if (!token[0])
        return Action::Ignore;

    static_cast<ISteamGameServer*>(ctx.This())->LogOn(token);
    return Action::Supersede;
}

HookReturn<void> SteamWorksPlugin::WasRestartRequestedPre(FunctionContext& ctx, bool bPost)
{
    if (!ctx.CallOriginal<bool>())
    {
        ctx.SetReturn<bool>(false);
        return Action::Supersede;
    }

    ISource2ModScriptForward* forward = g_pSource2ModNatives->FindScriptForward("SteamWorks_RestartRequested");
    const bool handled = forward && forward->GetFunctionCount() > 0 && forward->Call<int>() != 0;
    ctx.SetReturn<bool>(!handled);
    return Action::Supersede;
}

HookReturn<void> SteamWorksPlugin::OnActivated(EmptyContext& ctx, bool bPost)
{
    RegisterCallbacks();
    return Action::Ignore;
}

HookReturn<void> SteamWorksPlugin::OnDeactivated(EmptyContext& ctx, bool bPost)
{
    UnregisterCallbacks();
    return Action::Ignore;
}

void SteamWorksPlugin::RegisterCallbacks()
{
    if (m_bRegistered)
        return;
    m_bRegistered = true;

    RegisterUGCCallbacks();
    if (ISteamGameServer* gameServer = SteamGameServer())
    {
        m_hLogOnAnonymous = g_pSource2ModHooks->Hook(HookPoint::Function(m_pfnLogOnAnonymous), HookTarget::Instance(gameServer), { this, &SteamWorksPlugin::LogOnAnonymousPre });
        m_hWasRestartRequested = g_pSource2ModHooks->Hook(HookPoint::Function(m_pfnWasRestartRequested), HookTarget::Instance(gameServer), { this, &SteamWorksPlugin::WasRestartRequestedPre });
    }

    m_cbConnected.Register(this, &SteamWorksPlugin::OnServersConnected);
    m_cbConnectFailure.Register(this, &SteamWorksPlugin::OnServersConnectFailure);
    m_cbDisconnected.Register(this, &SteamWorksPlugin::OnServersDisconnected);
    m_cbValidate.Register(this, &SteamWorksPlugin::OnValidateTicket);
    m_cbGroupStatus.Register(this, &SteamWorksPlugin::OnGroupStatus);
    m_cbStatsReceived.Register(this, &SteamWorksPlugin::OnStatsReceived);
    m_cbStatsStored.Register(this, &SteamWorksPlugin::OnStatsStored);
    m_cbStatsUnloaded.Register(this, &SteamWorksPlugin::OnStatsUnloaded);
}

void SteamWorksPlugin::UnregisterCallbacks()
{
    if (!m_bRegistered)
        return;
    m_bRegistered = false;

    UnregisterUGCCallbacks();
    ClearGeneratedCalls();
    if (g_pGCManager)
        g_pGCManager->OnDeactivated();
    g_pSource2ModHooks->Unhook(m_hLogOnAnonymous);
    g_pSource2ModHooks->Unhook(m_hWasRestartRequested);
    m_hLogOnAnonymous = m_hWasRestartRequested = 0;

    m_cbConnected.Unregister();
    m_cbConnectFailure.Unregister();
    m_cbDisconnected.Unregister();
    m_cbValidate.Unregister();
    m_cbGroupStatus.Unregister();
    m_cbStatsReceived.Unregister();
    m_cbStatsStored.Unregister();
    m_cbStatsUnloaded.Unregister();
}

void SteamWorksPlugin::OnServersConnected(SteamServersConnected_t*)
{
    for (ISteamWorksListener* listener : m_listeners)
        listener->OnSteamServersConnected();
    Fire("SteamWorks_SteamServersConnected");
}

void SteamWorksPlugin::OnServersConnectFailure(SteamServerConnectFailure_t* pParam)
{
    for (ISteamWorksListener* listener : m_listeners)
        listener->OnSteamServersConnectFailure(pParam->m_eResult);
    Fire("SteamWorks_SteamServersConnectFailure", static_cast<int>(pParam->m_eResult));
}

void SteamWorksPlugin::OnServersDisconnected(SteamServersDisconnected_t* pParam)
{
    for (ISteamWorksListener* listener : m_listeners)
        listener->OnSteamServersDisconnected(pParam->m_eResult);
    Fire("SteamWorks_SteamServersDisconnected", static_cast<int>(pParam->m_eResult));
}

void SteamWorksPlugin::OnValidateTicket(ValidateAuthTicketResponse_t* pParam)
{
    if (pParam->m_eAuthSessionResponse != k_EAuthSessionResponseOK)
        return;

    m_owners[pParam->m_SteamID.GetAccountID()] = pParam->m_OwnerSteamID.GetAccountID();

    for (ISteamWorksListener* listener : m_listeners)
        listener->OnValidateClient(pParam->m_OwnerSteamID, pParam->m_SteamID);

    const int owner = static_cast<int>(pParam->m_OwnerSteamID.GetAccountID());
    const int user = static_cast<int>(pParam->m_SteamID.GetAccountID());
    Fire("SW_OnValidateClient", owner, user);
    Fire("SteamWorks_OnValidateClient", owner, user);
}

void SteamWorksPlugin::OnGroupStatus(GSClientGroupStatus_t* pParam)
{
    for (ISteamWorksListener* listener : m_listeners)
        listener->OnClientGroupStatus(pParam->m_SteamIDUser, pParam->m_SteamIDGroup, pParam->m_bMember, pParam->m_bOfficer);
    Fire("SteamWorks_OnClientGroupStatus", static_cast<int>(pParam->m_SteamIDUser.GetAccountID()), static_cast<int>(pParam->m_SteamIDGroup.GetAccountID()),
         pParam->m_bMember, pParam->m_bOfficer);
}

void SteamWorksPlugin::OnStatsReceived(GSStatsReceived_t* pParam)
{
    Fire("SteamWorks_OnUserStatsReceived", static_cast<int>(pParam->m_steamIDUser.GetAccountID()), static_cast<int>(pParam->m_eResult));
}

void SteamWorksPlugin::OnStatsStored(GSStatsStored_t* pParam)
{
    Fire("SteamWorks_OnUserStatsStored", static_cast<int>(pParam->m_steamIDUser.GetAccountID()), static_cast<int>(pParam->m_eResult));
}

void SteamWorksPlugin::OnStatsUnloaded(GSStatsUnloaded_t* pParam)
{
    Fire("SteamWorks_OnUserStatsUnloaded", static_cast<int>(pParam->m_steamIDUser.GetAccountID()));
}

bool SteamWorksPlugin::IsLoaded() const
{
    return SteamGameServer() != nullptr;
}

bool SteamWorksPlugin::IsConnected() const
{
    return SteamGameServer() && SteamGameServer()->BLoggedOn();
}

ISteamGameServer* SteamWorksPlugin::GameServer()
{
    return SteamGameServer();
}

ISteamGameServerStats* SteamWorksPlugin::Stats()
{
    return SteamGameServerStats();
}

ISteamHTTP* SteamWorksPlugin::HTTP()
{
    return SteamGameServerHTTP();
}

ISteamUGC* SteamWorksPlugin::UGC()
{
    return SteamGameServerUGC();
}

ISteamUtils* SteamWorksPlugin::Utils()
{
    return SteamGameServerUtils();
}

ISteamInventory* SteamWorksPlugin::Inventory()
{
    return SteamGameServerInventory();
}

ISteamNetworking* SteamWorksPlugin::Networking()
{
    return SteamGameServerNetworking();
}

ISteamNetworkingSockets* SteamWorksPlugin::NetworkingSockets()
{
    return SteamGameServerNetworkingSockets_SteamAPI();
}

ISteamNetworkingMessages* SteamWorksPlugin::NetworkingMessages()
{
    return SteamGameServerNetworkingMessages_SteamAPI();
}

ISteamGameCoordinator* SteamWorksPlugin::GameCoordinator()
{
    return g_pGCManager->GetGC();
}

bool SteamWorksPlugin::InjectGCMessage(uint32 nMsgType, const void* pData, uint32 nSize)
{
    return g_pGCManager->SendRaw(nMsgType, std::string(static_cast<const char*>(pData), nSize));
}

bool SteamWorksPlugin::SendGCMessage(uint32_t nMsg, const void* pBody, size_t nSize, void (*pfnOnDelivered)(void*), void* pContext)
{
    std::function<void()> done;
    if (pfnOnDelivered)
        done = [pfnOnDelivered, pContext]() { pfnOnDelivered(pContext); };
    return g_pGCManager->Send(nMsg, pBody, nSize, std::move(done));
}

void SteamWorksPlugin::AfterGCQueued(void (*pfnFn)(void*), void* pContext)
{
    g_pGCManager->AfterQueued([pfnFn, pContext]() { pfnFn(pContext); });
}

bool SteamWorksPlugin::HasGCSession() const
{
    return g_pGCManager->HasSession();
}

void SteamWorksPlugin::AddListener(ISteamWorksListener* pListener)
{
    if (pListener && std::find(m_listeners.begin(), m_listeners.end(), pListener) == m_listeners.end())
    {
        m_listeners.push_back(pListener);
        g_pGCManager->AddListener(pListener);
    }
}

void SteamWorksPlugin::RemoveListener(ISteamWorksListener* pListener)
{
    std::erase(m_listeners, pListener);
    g_pGCManager->RemoveListener(pListener);
}

uint32 SteamWorksPlugin::OwnerOf(uint32 nAccountId) const
{
    const auto it = m_owners.find(nAccountId);
    return it != m_owners.end() ? it->second : 0;
}

const char* SteamWorksPlugin::GetAuthor()
{
    return PLUGIN_AUTHOR;
}

const char* SteamWorksPlugin::GetName()
{
    return PLUGIN_DISPLAY_NAME;
}

const char* SteamWorksPlugin::GetDescription()
{
    return PLUGIN_DESCRIPTION;
}

const char* SteamWorksPlugin::GetVersion()
{
    return PLUGIN_FULL_VERSION;
}
