import {
  BookmarkPlus,
  Maximize2,
  Mic,
  MicOff,
  Minimize2,
  Plus,
  Send,
  Square,
  Trash2,
  Volume2,
  VolumeX,
  X,
} from "lucide-react";
import { useEffect, useRef, useState } from "react";
import type {
  AIProviderId,
  ChatMessage,
  ConnectionStatus,
  Conversation,
  GameProfile,
  OrbitCoreState,
} from "../types/orbit";
import { MessageText } from "./MessageText";
import { OrbitCore } from "./OrbitCore";

interface FloatingChatDockProps {
  coreState: OrbitCoreState;
  assistantName: string;
  providerLabel: string;
  providerId: AIProviderId;
  connectionStatus: ConnectionStatus;
  activeConversation: Conversation;
  conversations: Conversation[];
  activeGame: GameProfile | null;
  isExpanded: boolean;
  isSending: boolean;
  isOverlayMode?: boolean;
  voice: {
    sttSupported: boolean;
    ttsSupported: boolean;
    isListening: boolean;
    isSpeaking: boolean;
    interimTranscript: string;
    voiceError: string | null;
    clearVoiceError: () => void;
    onToggleMic: () => void;
    onSpeak: (text: string) => void;
    onStopSpeaking: () => void;
  };
  onToggleExpand: () => void;
  onCloseOverlay?: () => void;
  onSendMessage: (content: string) => void;
  onStopGeneration: () => void;
  onSelectConversation: (id: string) => void;
  onNewConversation: () => void;
  onDeleteConversation: (id: string) => void;
  onSaveMemory: (text: string, category?: "preference" | "game" | "hardware" | "general") => void;
  onReplyWithOffline?: (prompt: string) => void;
  onClearActiveError?: () => void;
}

const QUICK_PROMPTS = [
  "What's next on my checklist?",
  "Show my current loadout",
  "What do you remember?",
  "How do I connect PocketPal?",
];

function formatTime(ts: number): string {
  return new Date(ts).toLocaleTimeString([], { hour: "2-digit", minute: "2-digit" });
}

export function FloatingChatDock({
  coreState,
  assistantName,
  providerLabel,
  connectionStatus,
  activeConversation,
  conversations,
  activeGame,
  isExpanded,
  isSending,
  isOverlayMode = false,
  voice,
  onToggleExpand,
  onCloseOverlay,
  onSendMessage,
  onStopGeneration,
  onSelectConversation,
  onNewConversation,
  onDeleteConversation,
  onSaveMemory,
  onReplyWithOffline,
}: FloatingChatDockProps) {
  const [draft, setDraft] = useState("");
  const [savedNoticeId, setSavedNoticeId] = useState<string | null>(null);
  const messagesEndRef = useRef<HTMLDivElement | null>(null);
  const textareaRef = useRef<HTMLTextAreaElement | null>(null);

  useEffect(() => {
    messagesEndRef.current?.scrollIntoView({ behavior: "smooth" });
  }, [activeConversation.messages.length, isSending, isExpanded]);

  const submitDraft = () => {
    const trimmed = draft.trim();
    if (!trimmed || isSending) return;
    onSendMessage(trimmed);
    setDraft("");
    if (textareaRef.current) {
      textareaRef.current.style.height = "auto";
    }
  };

  const handleSaveAsMemory = (msg: ChatMessage) => {
    const snippet = msg.content.replace(/\*\*/g, "").slice(0, 220).trim();
    if (!snippet) return;
    onSaveMemory(snippet, activeGame ? "game" : "general");
    setSavedNoticeId(msg.id);
    window.setTimeout(() => setSavedNoticeId(null), 1800);
  };

  const showSidebar = isExpanded && !isOverlayMode;

  return (
    <div
      className={`flex flex-col overflow-hidden rounded-2xl border border-white/10 bg-[#0d1118]/95 backdrop-blur-xl transition-all duration-200 ${
        isOverlayMode
          ? "fixed bottom-20 right-4 z-40 h-[min(560px,calc(100dvh-7rem))] w-[min(410px,calc(100vw-2rem))] shadow-2xl shadow-black/60 md:bottom-6 md:right-6"
          : isExpanded
            ? "h-[calc(100dvh-8.5rem)] w-full lg:h-[calc(100dvh-7.5rem)]"
            : "w-full max-w-2xl"
      }`}
    >
      {/* Dock Header */}
      <div className="flex items-center justify-between gap-3 border-b border-white/10 px-4 py-3">
        <div className="flex min-w-0 items-center gap-3">
          {!isOverlayMode && isExpanded && (
            <OrbitCore state={coreState} size="mini" />
          )}
          <div className="min-w-0">
            <div className="flex items-center gap-2 text-sm font-semibold text-slate-100">
              <span className="truncate">{activeConversation.title}</span>
            </div>
            <div className="flex items-center gap-1.5 text-[11px] text-slate-400">
              <span className="truncate">{providerLabel}</span>
              <span aria-hidden="true">·</span>
              <span
                className={
                  connectionStatus.state === "auth_failed"
                    ? "text-rose-300"
                    : connectionStatus.state === "model_unavailable"
                      ? "text-amber-300"
                      : connectionStatus.state === "disconnected"
                        ? "text-slate-400"
                        : connectionStatus.state === "connecting"
                          ? "text-blue-300"
                          : "text-cyan-300/90"
                }
              >
                {connectionStatus.state === "ready"
                  ? "Offline ready"
                  : connectionStatus.state === "connected"
                    ? "Connected"
                    : connectionStatus.state === "connecting"
                      ? "Connecting…"
                      : connectionStatus.state === "auth_failed"
                        ? "Auth failed"
                        : connectionStatus.state === "model_unavailable"
                          ? "Model unavailable"
                          : "Disconnected"}
              </span>
              {activeGame && (
                <>
                  <span aria-hidden="true" className="hidden sm:inline">
                    ·
                  </span>
                  <span className="hidden truncate text-slate-300 sm:inline">{activeGame.title}</span>
                </>
              )}
            </div>
          </div>
        </div>

        <div className="flex shrink-0 items-center gap-1">
          <button
            type="button"
            onClick={onNewConversation}
            title="New conversation"
            aria-label="Start new conversation"
            className="inline-flex h-9 w-9 items-center justify-center rounded-lg text-slate-400 transition-colors hover:bg-white/5 hover:text-slate-100 focus-visible:outline-none focus-visible:ring-1 focus-visible:ring-cyan-400"
          >
            <Plus className="h-4 w-4" />
          </button>

          {!isOverlayMode && (
            <button
              type="button"
              onClick={onToggleExpand}
              title={isExpanded ? "Collapse to compact floating dock" : "Expand chat workspace"}
              aria-label={isExpanded ? "Collapse chat" : "Expand chat"}
              className="inline-flex h-9 w-9 items-center justify-center rounded-lg text-slate-400 transition-colors hover:bg-white/5 hover:text-slate-100 focus-visible:outline-none focus-visible:ring-1 focus-visible:ring-cyan-400"
            >
              {isExpanded ? <Minimize2 className="h-4 w-4" /> : <Maximize2 className="h-4 w-4" />}
            </button>
          )}

          {isOverlayMode && onCloseOverlay && (
            <button
              type="button"
              onClick={onCloseOverlay}
              aria-label="Close floating assistant"
              className="inline-flex h-9 w-9 items-center justify-center rounded-lg text-slate-400 transition-colors hover:bg-white/5 hover:text-slate-100 focus-visible:outline-none focus-visible:ring-1 focus-visible:ring-cyan-400"
            >
              <X className="h-4 w-4" />
            </button>
          )}
        </div>
      </div>

      {/* Main Split Body */}
      <div className="flex min-h-0 flex-1">
        {/* Conversation history sidebar (desktop expanded mode) */}
        {showSidebar && (
          <aside className="hidden w-64 shrink-0 flex-col border-r border-white/10 bg-[#0a0e14] md:flex">
            <div className="flex items-center justify-between px-4 py-3 text-xs text-slate-400">
              <span>Local history</span>
              <span className="font-mono tabular-nums">{conversations.length}</span>
            </div>
            <div className="flex-1 space-y-0.5 overflow-y-auto px-2 pb-3">
              {conversations.map((conv) => {
                const active = conv.id === activeConversation.id;
                return (
                  <div
                    key={conv.id}
                    className={`group flex items-center gap-1 rounded-lg px-2.5 py-2 transition-colors ${
                      active ? "bg-white/[0.07] text-slate-100" : "text-slate-400 hover:bg-white/[0.04] hover:text-slate-200"
                    }`}
                  >
                    <button
                      type="button"
                      onClick={() => onSelectConversation(conv.id)}
                      className="min-w-0 flex-1 text-left"
                    >
                      <div className="truncate text-[13px] font-medium">{conv.title}</div>
                      <div className="mt-0.5 font-mono text-[10px] tabular-nums text-slate-500">
                        {conv.messages.length} msg · {formatTime(conv.updatedAt)}
                      </div>
                    </button>
                    {conversations.length > 1 && (
                      <button
                        type="button"
                        onClick={() => onDeleteConversation(conv.id)}
                        aria-label={`Delete ${conv.title}`}
                        className="inline-flex h-7 w-7 shrink-0 items-center justify-center rounded-md text-slate-500 opacity-0 transition-opacity hover:bg-white/5 hover:text-rose-300 group-hover:opacity-100 focus-visible:opacity-100"
                      >
                        <Trash2 className="h-3.5 w-3.5" />
                      </button>
                    )}
                  </div>
                );
              })}
            </div>
          </aside>
        )}

        {/* Messages column */}
        <div className="flex min-w-0 flex-1 flex-col">
          <div
            className={`flex-1 space-y-4 overflow-y-auto px-4 py-4 ${
              isExpanded || isOverlayMode ? "min-h-[200px]" : "max-h-[300px]"
            }`}
          >
            {activeConversation.messages.map((msg) => {
              const isUser = msg.role === "user";
              return (
                <div
                  key={msg.id}
                  className={`orbit-fade-in flex flex-col ${isUser ? "items-end" : "items-start"}`}
                >
                  <div className="mb-1 flex items-center gap-2 text-[11px] text-slate-500">
                    <span>{isUser ? "You" : assistantName}</span>
                    <span aria-hidden="true">·</span>
                    <span className="font-mono tabular-nums">{formatTime(msg.timestamp)}</span>
                    {!isUser && msg.model && (
                      <>
                        <span aria-hidden="true">·</span>
                        <span className="font-mono text-slate-500">{msg.model}</span>
                      </>
                    )}
                    {!isUser && typeof msg.latencyMs === "number" && msg.latencyMs > 0 && (
                      <>
                        <span aria-hidden="true">·</span>
                        <span className="font-mono tabular-nums text-slate-500">{msg.latencyMs} ms</span>
                      </>
                    )}
                  </div>

                  {!isUser && msg.fallbackFrom && (
                    <div className="mb-1 text-[11px] text-amber-300/90">
                      Fallback to Offline Engine · {msg.fallbackReason ?? "Local server unavailable"}
                    </div>
                  )}

                  <div
                    className={`max-w-[92%] rounded-2xl px-4 py-3 text-sm sm:max-w-[82%] ${
                      isUser
                        ? "bg-blue-500/15 text-slate-100 border border-blue-400/20"
                        : msg.error
                          ? "bg-amber-500/10 text-amber-100 border border-amber-400/25"
                          : "bg-white/[0.035] text-slate-200 border border-white/[0.07]"
                    }`}
                  >
                    <MessageText text={msg.content} />
                    {!isUser && msg.error && msg.failedPrompt && onReplyWithOffline && (
                      <div className="mt-3 flex flex-wrap gap-2 border-t border-amber-400/20 pt-2.5">
                        <button
                          type="button"
                          onClick={() => onReplyWithOffline(msg.failedPrompt!)}
                          className="rounded-lg border border-cyan-400/35 bg-cyan-500/15 px-3 py-1.5 text-xs font-medium text-cyan-200 transition-colors hover:bg-cyan-500/25"
                        >
                          Reply with Offline Engine
                        </button>
                      </div>
                    )}
                  </div>

                  {!isUser && !msg.error && (
                    <div className="mt-1 flex items-center gap-3 px-1">
                      {voice.ttsSupported && (
                        <button
                          type="button"
                          onClick={() => (voice.isSpeaking ? voice.onStopSpeaking() : voice.onSpeak(msg.content))}
                          className="inline-flex items-center gap-1 text-[11px] text-slate-500 transition-colors hover:text-cyan-300"
                        >
                          {voice.isSpeaking ? (
                            <>
                              <VolumeX className="h-3 w-3" /> Stop
                            </>
                          ) : (
                            <>
                              <Volume2 className="h-3 w-3" /> Speak
                            </>
                          )}
                        </button>
                      )}
                      <button
                        type="button"
                        onClick={() => handleSaveAsMemory(msg)}
                        className="inline-flex items-center gap-1 text-[11px] text-slate-500 transition-colors hover:text-cyan-300"
                      >
                        <BookmarkPlus className="h-3 w-3" />
                        {savedNoticeId === msg.id ? "Saved locally" : "Remember"}
                      </button>
                    </div>
                  )}
                </div>
              );
            })}

            {isSending && (
              <div className="flex items-center gap-2 px-1 text-xs text-cyan-300/90">
                <span>{assistantName} is thinking…</span>
              </div>
            )}
            <div ref={messagesEndRef} />
          </div>

          {/* Voice interim / graceful warning */}
          {(voice.interimTranscript || voice.voiceError) && (
            <div className="flex items-center justify-between gap-2 border-t border-white/[0.06] bg-cyan-500/[0.04] px-4 py-2 text-xs">
              <span className={voice.voiceError ? "text-amber-300" : "text-cyan-200"}>
                {voice.voiceError || `Listening: “${voice.interimTranscript}”`}
              </span>
              {voice.voiceError && (
                <button
                  type="button"
                  onClick={voice.clearVoiceError}
                  className="text-slate-400 hover:text-slate-200 whitespace-nowrap"
                >
                  Dismiss
                </button>
              )}
            </div>
          )}

          {/* Quick prompts when thread is fresh */}
          {activeConversation.messages.length <= 2 && (
            <div className="flex gap-1.5 overflow-x-auto border-t border-white/[0.06] px-4 py-2">
              {QUICK_PROMPTS.map((prompt) => (
                <button
                  key={prompt}
                  type="button"
                  onClick={() => onSendMessage(prompt)}
                  className="whitespace-nowrap shrink-0 rounded-lg border border-white/10 bg-white/[0.03] px-2.5 py-1.5 text-xs text-slate-300 transition-colors hover:border-cyan-400/35 hover:bg-cyan-500/10 hover:text-slate-100"
                >
                  {prompt}
                </button>
              ))}
            </div>
          )}

          {/* Composer */}
          <div className="border-t border-white/10 p-3">
            <div className="flex items-end gap-2 rounded-xl border border-white/10 bg-[#080c12] px-3 py-2 focus-within:border-cyan-400/45">
              <textarea
                ref={textareaRef}
                rows={1}
                value={draft}
                onChange={(e) => {
                  setDraft(e.target.value);
                  e.target.style.height = "auto";
                  e.target.style.height = `${Math.min(e.target.scrollHeight, 120)}px`;
                }}
                onKeyDown={(e) => {
                  if (e.key === "Enter" && !e.shiftKey) {
                    e.preventDefault();
                    submitDraft();
                  }
                }}
                placeholder={`Ask ${assistantName}… (prefix /remember to store a note)`}
                className="max-h-[120px] min-h-[28px] flex-1 resize-none bg-transparent py-1 text-sm text-slate-100 placeholder:text-slate-500 focus:outline-none"
              />

              <button
                type="button"
                onClick={voice.onToggleMic}
                aria-label={voice.isListening ? "Stop voice input" : "Start voice input"}
                title={voice.sttSupported ? "Voice input" : "Voice input unavailable in this browser"}
                className={`inline-flex h-10 w-10 shrink-0 items-center justify-center rounded-lg transition-colors focus-visible:outline-none focus-visible:ring-1 focus-visible:ring-cyan-400 ${
                  voice.isListening
                    ? "bg-cyan-500/20 text-cyan-200 ring-1 ring-cyan-400/50"
                    : voice.sttSupported
                      ? "text-slate-400 hover:bg-white/5 hover:text-slate-100"
                      : "text-slate-600 hover:text-slate-400"
                }`}
              >
                {voice.isListening ? <MicOff className="h-4 w-4" /> : <Mic className="h-4 w-4" />}
              </button>

              {isSending ? (
                <button
                  type="button"
                  onClick={onStopGeneration}
                  aria-label="Stop response"
                  className="inline-flex h-10 w-10 shrink-0 items-center justify-center rounded-lg bg-slate-800 text-slate-200 transition-colors hover:bg-slate-700"
                >
                  <Square className="h-3.5 w-3.5 fill-current" />
                </button>
              ) : (
                <button
                  type="button"
                  onClick={submitDraft}
                  disabled={!draft.trim()}
                  aria-label="Send message"
                  className="inline-flex h-10 w-10 shrink-0 items-center justify-center rounded-lg bg-cyan-500 text-slate-950 transition-colors hover:bg-cyan-400 disabled:bg-slate-800 disabled:text-slate-500"
                >
                  <Send className="h-4 w-4" />
                </button>
              )}
            </div>
          </div>
        </div>
      </div>
    </div>
  );
}
