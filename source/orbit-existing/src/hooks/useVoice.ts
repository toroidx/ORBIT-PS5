import { useCallback, useEffect, useRef, useState } from "react";
import type { VoiceConfig } from "../types/orbit";

interface SpeechRecognitionResultLike {
  isFinal: boolean;
  [index: number]: { transcript: string };
}

interface SpeechRecognitionEventLike {
  resultIndex: number;
  results: ArrayLike<SpeechRecognitionResultLike>;
}

interface SpeechRecognitionErrorEventLike {
  error: string;
}

interface SpeechRecognitionInstance {
  continuous: boolean;
  interimResults: boolean;
  lang: string;
  onresult: ((event: SpeechRecognitionEventLike) => void) | null;
  onerror: ((event: SpeechRecognitionErrorEventLike) => void) | null;
  onend: (() => void) | null;
  start: () => void;
  stop: () => void;
  abort: () => void;
}

interface SpeechRecognitionConstructor {
  new (): SpeechRecognitionInstance;
}

function getSpeechRecognitionCtor(): SpeechRecognitionConstructor | null {
  if (typeof window === "undefined") return null;
  const w = window as unknown as {
    SpeechRecognition?: SpeechRecognitionConstructor;
    webkitSpeechRecognition?: SpeechRecognitionConstructor;
  };
  return w.SpeechRecognition ?? w.webkitSpeechRecognition ?? null;
}

function stripMarkdownForSpeech(text: string): string {
  return text
    .replace(/```[\s\S]*?```/g, " Code block omitted. ")
    .replace(/`([^`]+)`/g, "$1")
    .replace(/\*\*([^*]+)\*\*/g, "$1")
    .replace(/\*([^*]+)\*/g, "$1")
    .replace(/^[-*]\s+/gm, "")
    .replace(/\[([^\]]+)\]\([^)]+\)/g, "$1")
    .replace(/\s+/g, " ")
    .trim();
}

export function useVoice(config: VoiceConfig) {
  const sttSupported = Boolean(getSpeechRecognitionCtor());
  const ttsSupported = typeof window !== "undefined" && "speechSynthesis" in window;

  const [isListening, setIsListening] = useState(false);
  const [isSpeaking, setIsSpeaking] = useState(false);
  const [interimTranscript, setInterimTranscript] = useState("");
  const [voiceError, setVoiceError] = useState<string | null>(null);
  const [availableVoices, setAvailableVoices] = useState<SpeechSynthesisVoice[]>([]);

  const recognitionRef = useRef<SpeechRecognitionInstance | null>(null);

  useEffect(() => {
    if (!ttsSupported) return;
    const syncVoices = () => {
      try {
        const list = window.speechSynthesis.getVoices();
        const seen = new Set<string>();
        const unique = list.filter((voice) => {
          const id = `${voice.voiceURI}|${voice.lang}|${voice.name}`;
          if (seen.has(id)) return false;
          seen.add(id);
          return true;
        });
        setAvailableVoices(unique);
      } catch {
        setAvailableVoices([]);
      }
    };
    syncVoices();
    window.speechSynthesis.addEventListener("voiceschanged", syncVoices);
    return () => {
      window.speechSynthesis.removeEventListener("voiceschanged", syncVoices);
    };
  }, [ttsSupported]);

  const stopListening = useCallback(() => {
    if (recognitionRef.current) {
      try {
        recognitionRef.current.stop();
      } catch {
        // Ignore already-stopped recognition
      }
    }
    setIsListening(false);
  }, []);

  const startListening = useCallback(
    (onFinalTranscript: (transcript: string) => void) => {
      const Ctor = getSpeechRecognitionCtor();
      if (!Ctor) {
        setVoiceError("Voice input isn't supported in this browser. Type your message instead.");
        return;
      }

      // Stop TTS before opening the mic so it doesn't transcribe itself
      if (ttsSupported) {
        window.speechSynthesis.cancel();
        setIsSpeaking(false);
      }

      setVoiceError(null);
      setInterimTranscript("");

      try {
        const recognition = new Ctor();
        recognition.continuous = false;
        recognition.interimResults = true;
        recognition.lang = config.sttLanguage || "en-US";

        let finalChunk = "";

        recognition.onresult = (event) => {
          let interim = "";
          for (let i = event.resultIndex; i < event.results.length; i += 1) {
            const result = event.results[i];
            const transcript = result[0]?.transcript ?? "";
            if (result.isFinal) {
              finalChunk += transcript;
            } else {
              interim += transcript;
            }
          }
          setInterimTranscript(interim.trim() || finalChunk.trim());
        };

        recognition.onerror = (event) => {
          if (event.error === "not-allowed" || event.error === "service-not-allowed") {
            setVoiceError("Microphone permission denied. Enable mic access in your browser settings.");
          } else if (event.error === "no-speech") {
            setVoiceError("No speech detected. Tap the mic to try again.");
          } else if (event.error !== "aborted") {
            setVoiceError(`Voice input error: ${event.error}`);
          }
          setIsListening(false);
          setInterimTranscript("");
        };

        recognition.onend = () => {
          setIsListening(false);
          const cleaned = finalChunk.trim();
          setInterimTranscript("");
          if (cleaned) {
            onFinalTranscript(cleaned);
          }
          recognitionRef.current = null;
        };

        recognitionRef.current = recognition;
        setIsListening(true);
        recognition.start();
      } catch {
        setIsListening(false);
        setVoiceError("Could not start microphone input in this browser context.");
      }
    },
    [config.sttLanguage, ttsSupported],
  );

  const stopSpeaking = useCallback(() => {
    if (!ttsSupported) return;
    try {
      window.speechSynthesis.cancel();
    } catch {
      // Ignore cancel errors
    }
    setIsSpeaking(false);
  }, [ttsSupported]);

  const speak = useCallback(
    (rawText: string) => {
      if (!ttsSupported || !config.ttsEnabled) return;
      const cleaned = stripMarkdownForSpeech(rawText);
      if (!cleaned) return;

      try {
        window.speechSynthesis.cancel();
        const utterance = new SpeechSynthesisUtterance(cleaned);
        utterance.rate = Math.min(2, Math.max(0.6, config.rate));
        utterance.pitch = Math.min(1.8, Math.max(0.6, config.pitch));

        if (config.voiceURI) {
          const match = availableVoices.find(
            (v) =>
              `${v.voiceURI}||${v.lang}||${v.name}` === config.voiceURI ||
              v.voiceURI === config.voiceURI,
          );
          if (match) utterance.voice = match;
        }

        utterance.onstart = () => setIsSpeaking(true);
        utterance.onend = () => setIsSpeaking(false);
        utterance.onerror = () => setIsSpeaking(false);

        setIsSpeaking(true);
        window.speechSynthesis.speak(utterance);
      } catch {
        setIsSpeaking(false);
        setVoiceError("Text-to-speech playback failed in this browser.");
      }
    },
    [availableVoices, config.pitch, config.rate, config.ttsEnabled, config.voiceURI, ttsSupported],
  );

  useEffect(() => {
    return () => {
      recognitionRef.current?.abort();
      if (ttsSupported) {
        window.speechSynthesis.cancel();
      }
    };
  }, [ttsSupported]);

  return {
    sttSupported,
    ttsSupported,
    isListening,
    isSpeaking,
    interimTranscript,
    voiceError,
    availableVoices,
    clearVoiceError: () => setVoiceError(null),
    startListening,
    stopListening,
    speak,
    stopSpeaking,
  };
}
