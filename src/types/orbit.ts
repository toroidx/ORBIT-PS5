export type OrbitCoreState = "idle" | "listening" | "thinking" | "speaking";

export type AppView = "assistant" | "games" | "devices" | "settings";

export type AIProviderId = "offline" | "openai-compatible" | "gemini-proxy";

export type TonePresetId = "jarvis" | "tactical" | "archivist" | "concise";

export type VerbosityLevel = "brief" | "balanced" | "detailed";

export interface ChatMessage {
  id: string;
  role: "user" | "assistant";
  content: string;
  timestamp: number;
  provider?: AIProviderId;
  model?: string;
  error?: boolean;
  latencyMs?: number;
  fallbackFrom?: AIProviderId;
  fallbackReason?: string;
  failedPrompt?: string;
}

export interface Conversation {
  id: string;
  title: string;
  createdAt: number;
  updatedAt: number;
  gameId: string | null;
  messages: ChatMessage[];
}

export interface MemoryItem {
  id: string;
  text: string;
  category: "preference" | "game" | "hardware" | "general";
  createdAt: number;
  pinned: boolean;
}

export interface GameChecklistItem {
  id: string;
  label: string;
  done: boolean;
  group: string;
}

export interface GameGuide {
  id: string;
  title: string;
  category: string;
  content: string;
  updatedAt: number;
}

export interface GameProfile {
  id: string;
  title: string;
  platform: "PS5" | "PC / Laptop" | "Mobile" | "Multiplatform";
  status: "Playing" | "Backlog" | "Completed";
  currentGoal: string;
  loadout: string;
  notes: string;
  checklist: GameChecklistItem[];
  guides: GameGuide[];
  updatedAt: number;
}

export interface DeviceCapability {
  label: string;
  implemented: boolean;
  detail: string;
}

export interface DeviceProfile {
  id: "ps5" | "phone" | "laptop";
  name: string;
  subtitle: string;
  connectionLabel: string;
  isSimulated: boolean;
  endpointNote: string;
  ipAddress: string;
  port: string;
  notes: string;
  capabilities: DeviceCapability[];
}

export interface PersonalityConfig {
  assistantName: string;
  tonePreset: TonePresetId;
  verbosity: VerbosityLevel;
  customInstructions: string;
}

export type EndpointPresetId = "pocketpal" | "ollama" | "lmstudio" | "llamacpp" | "custom";

export interface OpenAICompatibleConfig {
  presetId: EndpointPresetId;
  protocol: "http" | "https";
  host: string;
  port: string;
  pathPrefix: string;
  baseUrl: string;
  model: string;
  temperature: number;
  maxTokens: number;
  useStreaming: boolean;
  requireToken: boolean;
  autoFallbackToOffline: boolean;
}

export interface VoiceConfig {
  ttsEnabled: boolean;
  autoSpeak: boolean;
  voiceURI: string;
  rate: number;
  pitch: number;
  sttLanguage: string;
}

export interface OrbitSettings {
  activeProvider: AIProviderId;
  geminiModel: "gemini-helium" | "gemini-3.5-flash-lite";
  personality: PersonalityConfig;
  openAICompatible: OpenAICompatibleConfig;
  voice: VoiceConfig;
  activeGameId: string | null;
  includeMemoryInContext: boolean;
  includeActiveGameInContext: boolean;
}

export type ConnectionState =
  | "disconnected"
  | "connecting"
  | "connected"
  | "model_unavailable"
  | "auth_failed"
  | "ready";

export type ConnectionDiagnostic =
  | "none"
  | "mixed-content"
  | "cors-or-network"
  | "timeout"
  | "auth"
  | "model-missing"
  | "invalid-url"
  | "http-error";

export interface ConnectionStatus {
  state: ConnectionState;
  label: string;
  detail: string;
  diagnostic?: ConnectionDiagnostic;
  endpointUrl?: string;
  httpStatus?: number;
  latencyMs?: number;
  models?: string[];
  checkedAt: number;
}

export interface OrbitExportBundle {
  version: number;
  exportedAt: string;
  conversations: Conversation[];
  memories: MemoryItem[];
  games: GameProfile[];
  devices: DeviceProfile[];
  settings: OrbitSettings;
}
