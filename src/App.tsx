import {
  Gamepad2,
  MessageSquare,
  Mic,
  Settings,
  Smartphone,
  VolumeX,
} from "lucide-react";
import { useCallback, useEffect, useMemo, useRef, useState } from "react";
import { ConnectionIndicator } from "./components/ConnectionIndicator";
import { DevicesView } from "./components/DevicesView";
import { FloatingChatDock } from "./components/FloatingChatDock";
import { GamesView } from "./components/GamesView";
import { OrbitCore } from "./components/OrbitCore";
import { SettingsView } from "./components/SettingsView";
import {
  DEFAULT_SETTINGS,
  INITIAL_CONVERSATIONS,
  INITIAL_DEVICES,
  INITIAL_GAMES,
  INITIAL_MEMORIES,
} from "./data/defaults";
import { useVoice } from "./hooks/useVoice";
import { offlineProvider } from "./services/ai/offlineProvider";
import {
  buildOpenAIEndpointUrl,
  LocalProviderError,
} from "./services/ai/openAICompatibleProvider";
import { getAIProvider } from "./services/ai/registry";
import {
  buildExportBundle,
  estimateStorageUsageKB,
  loadConversations,
  loadDevices,
  loadGames,
  loadMemories,
  loadSettings,
  parseImportBundle,
  saveConversations,
  saveDevices,
  saveGames,
  saveMemories,
  saveSettings,
} from "./services/storage";
import type {
  AppView,
  ChatMessage,
  ConnectionStatus,
  Conversation,
  DeviceProfile,
  GameProfile,
  MemoryItem,
  OrbitCoreState,
  OrbitSettings,
} from "./types/orbit";
import { buildSystemPrompt } from "./utils/promptBuilder";

const NAV_ITEMS: Array<{ id: AppView; label: string; icon: typeof MessageSquare }> = [
  { id: "assistant", label: "Assistant", icon: MessageSquare },
  { id: "games", label: "Games", icon: Gamepad2 },
  { id: "devices", label: "Devices", icon: Smartphone },
  { id: "settings", label: "Settings", icon: Settings },
];

function createConversation(gameId: string | null): Conversation {
  const now = Date.now();
  return {
    id: `conv-${now}`,
    title: "New session",
    createdAt: now,
    updatedAt: now,
    gameId,
    messages: [
      {
        id: `msg-${now}`,
        role: "assistant",
        content: "Standing by. Ask a question or tap the orb to speak.",
        timestamp: now,
      },
    ],
  };
}

export default function App() {
  const [view, setView] = useState<AppView>("assistant");
  const [isChatExpanded, setIsChatExpanded] = useState(false);
  const [isOverlayOpen, setIsOverlayOpen] = useState(false);

  const [conversations, setConversations] = useState<Conversation[]>(() => loadConversations());
  const [activeConversationId, setActiveConversationId] = useState<string>(
    () => loadConversations()[0]?.id ?? INITIAL_CONVERSATIONS[0].id,
  );
  const [memories, setMemories] = useState<MemoryItem[]>(() => loadMemories());
  const [games, setGames] = useState<GameProfile[]>(() => loadGames());
  const [devices, setDevices] = useState<DeviceProfile[]>(() => loadDevices());
  const [settings, setSettings] = useState<OrbitSettings>(() => loadSettings());

  // Optional local server token is kept strictly in React memory — never persisted
  const [ephemeralLocalToken, setEphemeralLocalToken] = useState("");
  const [isSending, setIsSending] = useState(false);
  const abortControllerRef = useRef<AbortController | null>(null);

  const [connectionStatus, setConnectionStatus] = useState<ConnectionStatus>({
    state: "ready",
    label: "Offline Engine ready",
    detail: "Running locally in your browser · No external server required",
    latencyMs: 0,
    checkedAt: Date.now(),
  });

  const [storageUsageKB, setStorageUsageKB] = useState<number>(() => estimateStorageUsageKB());

  const voice = useVoice(settings.voice);

  // Persist local data whenever state changes
  useEffect(() => {
    saveConversations(conversations);
    setStorageUsageKB(estimateStorageUsageKB());
  }, [conversations]);

  useEffect(() => {
    saveMemories(memories);
    setStorageUsageKB(estimateStorageUsageKB());
  }, [memories]);

  useEffect(() => {
    saveGames(games);
    setStorageUsageKB(estimateStorageUsageKB());
  }, [games]);

  useEffect(() => {
    saveDevices(devices);
    setStorageUsageKB(estimateStorageUsageKB());
  }, [devices]);

  useEffect(() => {
    saveSettings(settings);
    setStorageUsageKB(estimateStorageUsageKB());
  }, [settings]);

  const activeProvider = useMemo(
    () => getAIProvider(settings.activeProvider),
    [settings.activeProvider],
  );

  const activeGame = useMemo(
    () => games.find((g) => g.id === settings.activeGameId) ?? null,
    [games, settings.activeGameId],
  );

  const activeConversation = useMemo(
    () => conversations.find((c) => c.id === activeConversationId) ?? conversations[0],
    [conversations, activeConversationId],
  );

  // Real connection probe whenever active provider or endpoint changes
  const runConnectionCheck = useCallback(
    async (overrideSettings?: OrbitSettings) => {
      const targetSettings = overrideSettings ?? settings;
      const provider = getAIProvider(targetSettings.activeProvider);
      setConnectionStatus({
        state: "connecting",
        label: "Connecting…",
        detail: `Probing ${provider.label}${targetSettings.activeProvider === "openai-compatible" ? " (/v1/models)" : ""}`,
        checkedAt: Date.now(),
      });
      const result = await provider.checkConnection(targetSettings, ephemeralLocalToken);
      setConnectionStatus(result);
    },
    [ephemeralLocalToken, settings],
  );

  useEffect(() => {
    void runConnectionCheck();
    // eslint-disable-next-line react-hooks/exhaustive-deps
  }, [
    settings.activeProvider,
    settings.openAICompatible.baseUrl,
    settings.openAICompatible.requireToken,
  ]);

  // Compute live animated ORBIT core state
  const coreState: OrbitCoreState = voice.isListening
    ? "listening"
    : isSending
      ? "thinking"
      : voice.isSpeaking
        ? "speaking"
        : "idle";

  const coreStateText =
    coreState === "listening"
      ? "Listening"
      : coreState === "thinking"
        ? "Thinking"
        : coreState === "speaking"
          ? "Speaking"
          : "Standing by";

  const handleUpdateSettings = useCallback((patch: Partial<OrbitSettings>) => {
    setSettings((prev) => ({ ...prev, ...patch }));
  }, []);

  const handleSaveMemory = useCallback(
    (text: string, category: MemoryItem["category"] = "general") => {
      const cleaned = text.trim();
      if (!cleaned) return;
      setMemories((prev) => [
        {
          id: `mem-${Date.now()}-${Math.random().toString(36).slice(2, 6)}`,
          text: cleaned,
          category,
          createdAt: Date.now(),
          pinned: false,
        },
        ...prev,
      ]);
    },
    [],
  );

  const handleNewConversation = useCallback(() => {
    const fresh = createConversation(settings.activeGameId);
    setConversations((prev) => [fresh, ...prev]);
    setActiveConversationId(fresh.id);
    if (view !== "assistant" && !isOverlayOpen) {
      setIsOverlayOpen(true);
    }
  }, [isOverlayOpen, settings.activeGameId, view]);

  const handleDeleteConversation = useCallback(
    (id: string) => {
      setConversations((prev) => {
        if (prev.length <= 1) return prev;
        const filtered = prev.filter((c) => c.id !== id);
        if (activeConversationId === id) {
          setActiveConversationId(filtered[0].id);
        }
        return filtered;
      });
    },
    [activeConversationId],
  );

  const handleStopGeneration = useCallback(() => {
    abortControllerRef.current?.abort();
    abortControllerRef.current = null;
    setIsSending(false);
  }, []);

  const handleSendMessage = useCallback(
    async (rawText: string) => {
      const content = rawText.trim();
      if (!content || isSending) return;

      const convId = activeConversation.id;
      const now = Date.now();

      // Built-in local memory shortcut: /remember <fact>
      if (content.toLowerCase().startsWith("/remember ")) {
        const fact = content.slice(10).trim();
        if (fact) {
          handleSaveMemory(fact, activeGame ? "game" : "general");
          const userMsg: ChatMessage = {
            id: `u-${now}`,
            role: "user",
            content,
            timestamp: now,
          };
          const replyMsg: ChatMessage = {
            id: `a-${now + 1}`,
            role: "assistant",
            content: `Stored locally in memory: *“${fact}”*`,
            timestamp: now + 1,
            provider: "offline",
            model: "local-memory",
          };
          setConversations((prev) =>
            prev.map((c) =>
              c.id === convId
                ? { ...c, updatedAt: now + 1, messages: [...c.messages, userMsg, replyMsg] }
                : c,
            ),
          );
          if (settings.voice.autoSpeak) {
            voice.speak(`Stored locally: ${fact}`);
          }
          return;
        }
      }

      const userMessage: ChatMessage = {
        id: `u-${now}`,
        role: "user",
        content,
        timestamp: now,
      };
      const assistantPlaceholderId = `a-${now + 1}`;
      const historyForRequest = [...activeConversation.messages, userMessage].map((m) => ({
        role: m.role,
        content: m.content,
      }));

      setConversations((prev) =>
        prev.map((c) => {
          if (c.id !== convId) return c;
          const isDefaultTitle = c.title === "New session" || c.title === "Session Ready";
          const nextTitle =
            isDefaultTitle && c.messages.length <= 2
              ? content.slice(0, 34) + (content.length > 34 ? "…" : "")
              : c.title;
          return {
            ...c,
            title: nextTitle,
            updatedAt: now,
            gameId: settings.activeGameId,
            messages: [
              ...c.messages,
              userMessage,
              {
                id: assistantPlaceholderId,
                role: "assistant",
                content: "",
                timestamp: now + 1,
                provider: settings.activeProvider,
              },
            ],
          };
        }),
      );

      setIsSending(true);
      const controller = new AbortController();
      abortControllerRef.current = controller;

      const systemInstruction = buildSystemPrompt({
        settings,
        memories,
        activeGame,
      });

      try {
        const result = await activeProvider.sendMessage({
          messages: historyForRequest,
          systemInstruction,
          settings,
          memories,
          activeGame,
          ephemeralLocalToken,
          signal: controller.signal,
          onToken: (accumulatedText) => {
            setConversations((prev) =>
              prev.map((c) =>
                c.id === convId
                  ? {
                      ...c,
                      messages: c.messages.map((m) =>
                        m.id === assistantPlaceholderId ? { ...m, content: accumulatedText } : m,
                      ),
                    }
                  : c,
              ),
            );
          },
        });

        setConversations((prev) =>
          prev.map((c) =>
            c.id === convId
              ? {
                  ...c,
                  updatedAt: Date.now(),
                  messages: c.messages.map((m) =>
                    m.id === assistantPlaceholderId
                      ? {
                          ...m,
                          content: result.text,
                          provider: result.provider,
                          model: result.model,
                          latencyMs: result.latencyMs,
                          error: false,
                        }
                      : m,
                  ),
                }
              : c,
          ),
        );

        if (settings.voice.autoSpeak) {
          voice.speak(result.text);
        }
      } catch (error) {
        if (controller.signal.aborted) {
          setConversations((prev) =>
            prev.map((c) =>
              c.id === convId
                ? {
                    ...c,
                    messages: c.messages.filter((m) => m.id !== assistantPlaceholderId),
                  }
                : c,
            ),
          );
          return;
        }

        const isLocalError = error instanceof LocalProviderError;
        const message =
          error instanceof Error
            ? error.message
            : "Something went wrong while contacting the selected AI provider.";

        // Update the honest live connection state when an OpenAI-compatible request fails
        if (isLocalError && settings.activeProvider === "openai-compatible") {
          const stateLabel =
            error.connectionState === "auth_failed"
              ? "Authentication failed"
              : error.connectionState === "model_unavailable"
                ? "Model unavailable"
                : "Disconnected";

          setConnectionStatus({
            state: error.connectionState,
            label: stateLabel,
            detail: message,
            diagnostic: error.diagnostic,
            endpointUrl: settings.openAICompatible.baseUrl,
            httpStatus: error.httpStatus,
            checkedAt: Date.now(),
          });

          if (settings.openAICompatible.autoFallbackToOffline) {
            const fallbackResult = await offlineProvider.sendMessage({
              messages: historyForRequest,
              systemInstruction,
              settings,
              memories,
              activeGame,
            });
            setConversations((prev) =>
              prev.map((c) =>
                c.id === convId
                  ? {
                      ...c,
                      updatedAt: Date.now(),
                      messages: c.messages.map((m) =>
                        m.id === assistantPlaceholderId
                          ? {
                              ...m,
                              content: fallbackResult.text,
                              provider: "offline",
                              model: fallbackResult.model,
                              latencyMs: fallbackResult.latencyMs,
                              error: false,
                              fallbackFrom: "openai-compatible",
                              fallbackReason: stateLabel,
                            }
                          : m,
                      ),
                    }
                  : c,
              ),
            );
            if (settings.voice.autoSpeak) {
              voice.speak(fallbackResult.text);
            }
            return;
          }
        }

        setConversations((prev) =>
          prev.map((c) =>
            c.id === convId
              ? {
                  ...c,
                  updatedAt: Date.now(),
                  messages: c.messages.map((m) =>
                    m.id === assistantPlaceholderId
                      ? {
                          ...m,
                          content: message,
                          error: true,
                          provider: settings.activeProvider,
                          failedPrompt: content,
                        }
                      : m,
                  ),
                }
              : c,
          ),
        );
      } finally {
        setIsSending(false);
        abortControllerRef.current = null;
      }
    },
    [
      activeConversation,
      activeGame,
      activeProvider,
      ephemeralLocalToken,
      handleSaveMemory,
      isSending,
      memories,
      settings,
      voice,
    ],
  );

  const handleReplyWithOffline = useCallback(
    async (prompt: string) => {
      if (isSending) return;
      const convId = activeConversation.id;
      const now = Date.now();
      const systemInstruction = buildSystemPrompt({ settings, memories, activeGame });
      setIsSending(true);
      try {
        const result = await offlineProvider.sendMessage({
          messages: [{ role: "user", content: prompt }],
          systemInstruction,
          settings,
          memories,
          activeGame,
        });
        setConversations((prev) =>
          prev.map((c) =>
            c.id === convId
              ? {
                  ...c,
                  updatedAt: now,
                  messages: [
                    ...c.messages,
                    {
                      id: `a-fb-${now}`,
                      role: "assistant",
                      content: result.text,
                      timestamp: now,
                      provider: "offline",
                      model: result.model,
                      latencyMs: result.latencyMs,
                      fallbackFrom: settings.activeProvider,
                      fallbackReason: "Manual offline fallback",
                    },
                  ],
                }
              : c,
          ),
        );
        if (settings.voice.autoSpeak) {
          voice.speak(result.text);
        }
      } finally {
        setIsSending(false);
      }
    },
    [activeConversation.id, activeGame, isSending, memories, settings, voice],
  );

  const handleToggleMic = useCallback(() => {
    if (voice.isListening) {
      voice.stopListening();
    } else {
      voice.startListening((transcript) => {
        void handleSendMessage(transcript);
      });
    }
  }, [handleSendMessage, voice]);

  const handleAddGame = useCallback((game: Omit<GameProfile, "id" | "updatedAt">) => {
    const newGame: GameProfile = {
      ...game,
      id: `game-${Date.now()}`,
      updatedAt: Date.now(),
    };
    setGames((prev) => [newGame, ...prev]);
    setSettings((prev) => ({ ...prev, activeGameId: newGame.id }));
  }, []);

  const handleUpdateGame = useCallback((id: string, patch: Partial<GameProfile>) => {
    setGames((prev) => prev.map((g) => (g.id === id ? { ...g, ...patch } : g)));
  }, []);

  const handleDeleteGame = useCallback((id: string) => {
    setGames((prev) => prev.filter((g) => g.id !== id));
    setSettings((prev) => (prev.activeGameId === id ? { ...prev, activeGameId: null } : prev));
  }, []);

  const handleUpdateDevice = useCallback(
    (id: DeviceProfile["id"], patch: Partial<DeviceProfile>) => {
      setDevices((prev) => prev.map((d) => (d.id === id ? { ...d, ...patch } : d)));
    },
    [],
  );

  const handleApplyPocketPalEndpoint = useCallback(
    (host: string, port: string, presetId: "pocketpal" | "ollama") => {
      const baseUrl = buildOpenAIEndpointUrl({
        protocol: "http",
        host,
        port,
        pathPrefix: "/v1",
      });
      const nextSettings: OrbitSettings = {
        ...settings,
        activeProvider: "openai-compatible",
        openAICompatible: {
          ...settings.openAICompatible,
          presetId,
          protocol: "http",
          host,
          port,
          pathPrefix: "/v1",
          baseUrl,
        },
      };
      setSettings(nextSettings);
      void runConnectionCheck(nextSettings);
      setView("settings");
    },
    [runConnectionCheck, settings],
  );

  const handleExportBackup = useCallback(() => {
    const bundle = buildExportBundle({
      conversations,
      memories,
      games,
      devices,
      settings,
    });
    const blob = new Blob([JSON.stringify(bundle, null, 2)], { type: "application/json" });
    const url = URL.createObjectURL(blob);
    const link = document.createElement("a");
    link.href = url;
    link.download = `orbit-backup-${new Date().toISOString().slice(0, 10)}.json`;
    document.body.appendChild(link);
    link.click();
    link.remove();
    URL.revokeObjectURL(url);
  }, [conversations, devices, games, memories, settings]);

  const handleImportBackup = useCallback((raw: string): boolean => {
    const parsed = parseImportBundle(raw);
    if (!parsed) return false;
    setConversations(parsed.conversations);
    setActiveConversationId(parsed.conversations[0]?.id ?? INITIAL_CONVERSATIONS[0].id);
    setMemories(parsed.memories);
    setGames(parsed.games);
    setDevices(parsed.devices);
    setSettings(parsed.settings);
    return true;
  }, []);

  const handleResetAllData = useCallback(() => {
    setConversations(INITIAL_CONVERSATIONS);
    setActiveConversationId(INITIAL_CONVERSATIONS[0].id);
    setMemories(INITIAL_MEMORIES);
    setGames(INITIAL_GAMES);
    setDevices(INITIAL_DEVICES);
    setSettings(DEFAULT_SETTINGS);
    setEphemeralLocalToken("");
  }, []);

  const voiceDockProps = {
    sttSupported: voice.sttSupported,
    ttsSupported: voice.ttsSupported,
    isListening: voice.isListening,
    isSpeaking: voice.isSpeaking,
    interimTranscript: voice.interimTranscript,
    voiceError: voice.voiceError,
    clearVoiceError: voice.clearVoiceError,
    onToggleMic: handleToggleMic,
    onSpeak: voice.speak,
    onStopSpeaking: voice.stopSpeaking,
  };

  return (
    <div className="relative flex min-h-dvh flex-col bg-[#07090d] text-[#e6edf5]">
      {/* Subtle ambient background vignette */}
      <div
        aria-hidden="true"
        className="pointer-events-none fixed inset-0 overflow-hidden"
        style={{
          background:
            "radial-gradient(circle at 50% 18%, rgba(34, 211, 238, 0.055), transparent 46%), radial-gradient(circle at 82% 88%, rgba(59, 130, 246, 0.045), transparent 42%)",
        }}
      />

      {/* Top Bar Contract: [Brand] — [4 nav links] — [1 primary action] */}
      <header className="sticky top-0 z-30 border-b border-white/[0.08] bg-[#07090d]/85 backdrop-blur-md">
        <div className="mx-auto flex h-14 max-w-6xl items-center justify-between gap-8 px-4 sm:px-6">
          <button
            type="button"
            onClick={() => setView("assistant")}
            className="text-base font-semibold tracking-[0.22em] text-slate-100 whitespace-nowrap shrink-0 focus-visible:outline-none focus-visible:ring-1 focus-visible:ring-cyan-400"
          >
            {settings.personality.assistantName.trim().toUpperCase() || "ORBIT"}
          </button>

          <nav aria-label="Primary navigation" className="hidden items-center gap-7 md:flex">
            {NAV_ITEMS.map((item) => {
              const active = view === item.id;
              return (
                <button
                  key={item.id}
                  type="button"
                  onClick={() => {
                    setView(item.id);
                    if (item.id === "assistant") setIsOverlayOpen(false);
                  }}
                  className={`relative py-1 text-sm transition-colors whitespace-nowrap shrink-0 focus-visible:outline-none focus-visible:ring-1 focus-visible:ring-cyan-400 ${
                    active ? "font-medium text-slate-100" : "text-slate-400 hover:text-slate-200"
                  }`}
                >
                  {item.label}
                  {active && (
                    <span
                      aria-hidden="true"
                      className="absolute inset-x-0 -bottom-[17px] h-px bg-cyan-400"
                    />
                  )}
                </button>
              );
            })}
          </nav>

          <button
            type="button"
            onClick={() => {
              if (view === "assistant") {
                setIsChatExpanded((prev) => !prev);
              } else {
                handleNewConversation();
              }
            }}
            className="rounded-lg border border-white/12 bg-white/[0.04] px-3.5 py-1.5 text-xs font-medium text-slate-100 transition-colors hover:border-cyan-400/45 hover:bg-cyan-500/10 whitespace-nowrap shrink-0"
          >
            {view === "assistant"
              ? isChatExpanded
                ? "Float core"
                : "Expand chat"
              : "New chat"}
          </button>
        </div>
      </header>

      {/* Main Content Stage */}
      <main className="relative z-10 flex flex-1 flex-col px-4 py-6 sm:px-6">
        {view === "assistant" && (
          <div
            className={`mx-auto flex w-full flex-1 flex-col ${
              isChatExpanded ? "max-w-5xl" : "max-w-3xl items-center justify-between gap-6 pb-20 md:justify-center md:gap-8 md:pb-6"
            }`}
          >
            {!isChatExpanded ? (
              /* Compact Floating Companion Stage */
              <div className="flex w-full flex-1 flex-col items-center justify-center gap-5 pt-2">
                <OrbitCore
                  state={coreState}
                  size="hero"
                  onClick={handleToggleMic}
                  ariaLabel={
                    voice.isListening
                      ? "Stop listening"
                      : "Tap ORBIT core to start voice input"
                  }
                />

                <div className="flex flex-col items-center gap-2 text-center">
                  <div className="text-sm font-medium tracking-wide text-slate-200">
                    {coreStateText}
                    {activeGame && (
                      <>
                        <span aria-hidden="true" className="mx-2 text-slate-600">
                          ·
                        </span>
                        <span className="font-normal text-slate-400">{activeGame.title}</span>
                      </>
                    )}
                  </div>

                  <ConnectionIndicator
                    providerShortLabel={activeProvider.shortLabel}
                    status={connectionStatus}
                    onRefresh={() => void runConnectionCheck()}
                    compact
                  />

                  <div className="mt-1 flex items-center gap-3">
                    <button
                      type="button"
                      onClick={handleToggleMic}
                      className={`inline-flex h-9 items-center gap-1.5 rounded-lg border px-3 text-xs transition-colors whitespace-nowrap ${
                        voice.isListening
                          ? "border-cyan-400/50 bg-cyan-500/15 text-cyan-200"
                          : "border-white/10 bg-white/[0.03] text-slate-300 hover:border-white/20 hover:text-slate-100"
                      }`}
                    >
                      <Mic className="h-3.5 w-3.5" />
                      {voice.isListening ? "Stop mic" : "Speak"}
                    </button>

                    {voice.isSpeaking && (
                      <button
                        type="button"
                        onClick={voice.stopSpeaking}
                        className="inline-flex h-9 items-center gap-1.5 rounded-lg border border-cyan-400/40 bg-cyan-500/10 px-3 text-xs text-cyan-200 whitespace-nowrap"
                      >
                        <VolumeX className="h-3.5 w-3.5" />
                        Mute
                      </button>
                    )}
                  </div>
                </div>

                {/* Compact Floating Chat Dock */}
                <div className="mt-2 flex w-full justify-center">
                  <FloatingChatDock
                    coreState={coreState}
                    assistantName={settings.personality.assistantName || "ORBIT"}
                    providerLabel={activeProvider.shortLabel}
                    providerId={settings.activeProvider}
                    connectionStatus={connectionStatus}
                    activeConversation={activeConversation}
                    conversations={conversations}
                    activeGame={activeGame}
                    isExpanded={false}
                    isSending={isSending}
                    voice={voiceDockProps}
                    onToggleExpand={() => setIsChatExpanded(true)}
                    onSendMessage={(text) => void handleSendMessage(text)}
                    onStopGeneration={handleStopGeneration}
                    onSelectConversation={setActiveConversationId}
                    onNewConversation={handleNewConversation}
                    onDeleteConversation={handleDeleteConversation}
                    onSaveMemory={handleSaveMemory}
                    onReplyWithOffline={(prompt) => void handleReplyWithOffline(prompt)}
                  />
                </div>
              </div>
            ) : (
              /* Expanded Chat Workspace */
              <FloatingChatDock
                coreState={coreState}
                assistantName={settings.personality.assistantName || "ORBIT"}
                providerLabel={activeProvider.shortLabel}
                providerId={settings.activeProvider}
                connectionStatus={connectionStatus}
                activeConversation={activeConversation}
                conversations={conversations}
                activeGame={activeGame}
                isExpanded
                isSending={isSending}
                voice={voiceDockProps}
                onToggleExpand={() => setIsChatExpanded(false)}
                onSendMessage={(text) => void handleSendMessage(text)}
                onStopGeneration={handleStopGeneration}
                onSelectConversation={setActiveConversationId}
                onNewConversation={handleNewConversation}
                onDeleteConversation={handleDeleteConversation}
                onSaveMemory={handleSaveMemory}
                onReplyWithOffline={(prompt) => void handleReplyWithOffline(prompt)}
              />
            )}
          </div>
        )}

        {view === "games" && (
          <GamesView
            games={games}
            activeGameId={settings.activeGameId}
            onSetActiveGame={(id) => handleUpdateSettings({ activeGameId: id })}
            onAddGame={handleAddGame}
            onUpdateGame={handleUpdateGame}
            onDeleteGame={handleDeleteGame}
            onAskOrbitAboutGame={(prompt) => {
              setView("assistant");
              void handleSendMessage(prompt);
            }}
          />
        )}

        {view === "devices" && (
          <DevicesView
            devices={devices}
            connectionStatus={connectionStatus}
            activeEndpointUrl={settings.openAICompatible.baseUrl}
            activeProviderId={settings.activeProvider}
            onUpdateDevice={handleUpdateDevice}
            onApplyPocketPalEndpoint={handleApplyPocketPalEndpoint}
          />
        )}

        {view === "settings" && (
          <SettingsView
            settings={settings}
            connectionStatus={connectionStatus}
            memories={memories}
            storageUsageKB={storageUsageKB}
            ephemeralLocalToken={ephemeralLocalToken}
            voiceSupport={{
              sttSupported: voice.sttSupported,
              ttsSupported: voice.ttsSupported,
              availableVoices: voice.availableVoices,
            }}
            onUpdateSettings={handleUpdateSettings}
            onUpdateEphemeralToken={setEphemeralLocalToken}
            onTestConnection={() => void runConnectionCheck()}
            onTestSpeech={() =>
              voice.speak(
                `${settings.personality.assistantName || "ORBIT"} voice output is active and calibrated.`,
              )
            }
            onAddMemory={handleSaveMemory}
            onTogglePinMemory={(id) =>
              setMemories((prev) =>
                prev.map((m) => (m.id === id ? { ...m, pinned: !m.pinned } : m)),
              )
            }
            onDeleteMemory={(id) =>
              setMemories((prev) => prev.filter((m) => m.id !== id))
            }
            onExportBackup={handleExportBackup}
            onImportBackup={handleImportBackup}
            onResetAllData={handleResetAllData}
          />
        )}
      </main>

      {/* Unobtrusive Mini Floating ORBIT Orb on secondary pages */}
      {view !== "assistant" && (
        <>
          {!isOverlayOpen ? (
            <div className="fixed bottom-18 right-4 z-40 md:bottom-6 md:right-6">
              <OrbitCore
                state={coreState}
                size="mini"
                onClick={() => setIsOverlayOpen(true)}
                ariaLabel="Open floating ORBIT assistant"
              />
            </div>
          ) : (
            <FloatingChatDock
              coreState={coreState}
              assistantName={settings.personality.assistantName || "ORBIT"}
              providerLabel={activeProvider.shortLabel}
              providerId={settings.activeProvider}
              connectionStatus={connectionStatus}
              activeConversation={activeConversation}
              conversations={conversations}
              activeGame={activeGame}
              isExpanded={false}
              isSending={isSending}
              isOverlayMode
              voice={voiceDockProps}
              onToggleExpand={() => {
                setIsOverlayOpen(false);
                setIsChatExpanded(true);
                setView("assistant");
              }}
              onCloseOverlay={() => setIsOverlayOpen(false)}
              onSendMessage={(text) => void handleSendMessage(text)}
              onStopGeneration={handleStopGeneration}
              onSelectConversation={setActiveConversationId}
              onNewConversation={handleNewConversation}
              onDeleteConversation={handleDeleteConversation}
              onSaveMemory={handleSaveMemory}
              onReplyWithOffline={(prompt) => void handleReplyWithOffline(prompt)}
            />
          )}
        </>
      )}

      {/* Mobile Bottom Navigation Bar (56px height, thumb-friendly) */}
      <nav
        aria-label="Mobile navigation"
        className="fixed inset-x-0 bottom-0 z-30 grid h-14 grid-cols-4 border-t border-white/[0.08] bg-[#07090d]/92 backdrop-blur-lg md:hidden"
      >
        {NAV_ITEMS.map((item) => {
          const Icon = item.icon;
          const active = view === item.id;
          return (
            <button
              key={item.id}
              type="button"
              onClick={() => {
                setView(item.id);
                if (item.id === "assistant") setIsOverlayOpen(false);
              }}
              className={`flex min-h-[44px] flex-col items-center justify-center gap-0.5 text-[10px] transition-colors ${
                active ? "font-medium text-cyan-300" : "text-slate-400"
              }`}
            >
              <Icon className="h-[18px] w-[18px]" aria-hidden="true" />
              <span>{item.label}</span>
            </button>
          );
        })}
      </nav>
    </div>
  );
}
