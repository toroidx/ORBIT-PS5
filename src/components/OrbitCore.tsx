import type { OrbitCoreState } from "../types/orbit";

interface OrbitCoreProps {
  state: OrbitCoreState;
  size?: "hero" | "compact" | "mini";
  onClick?: () => void;
  ariaLabel?: string;
}

const STATE_LABELS: Record<OrbitCoreState, string> = {
  idle: "Idle",
  listening: "Listening",
  thinking: "Thinking",
  speaking: "Speaking",
};

const SIZE_CLASS: Record<NonNullable<OrbitCoreProps["size"]>, string> = {
  hero: "h-44 w-44 sm:h-52 sm:w-52",
  compact: "h-24 w-24",
  mini: "h-12 w-12",
};

export function OrbitCore({ state, size = "hero", onClick, ariaLabel }: OrbitCoreProps) {
  const isHero = size === "hero";
  const isMini = size === "mini";

  const coreAnimClass =
    state === "listening"
      ? "orbit-core-listening"
      : state === "thinking"
        ? "orbit-core-thinking"
        : state === "speaking"
          ? "orbit-core-speaking"
          : "orbit-core-idle";

  const outerSpinClass =
    state === "thinking"
      ? "orbit-ring-spin-fast"
      : state === "listening"
        ? "orbit-ring-spin"
        : "orbit-ring-spin";

  const innerSpinClass =
    state === "thinking"
      ? "orbit-ring-reverse-fast"
      : "orbit-ring-reverse";

  const accentStroke =
    state === "listening"
      ? "#38bdf8"
      : state === "thinking"
        ? "#60a5fa"
        : state === "speaking"
          ? "#22d3ee"
          : "#0891b2";

  const glowBg =
    state === "listening"
      ? "radial-gradient(circle, rgba(56,189,248,0.28) 0%, rgba(59,130,246,0.12) 42%, rgba(7,9,13,0) 72%)"
      : state === "speaking"
        ? "radial-gradient(circle, rgba(34,211,238,0.32) 0%, rgba(59,130,246,0.14) 44%, rgba(7,9,13,0) 72%)"
        : state === "thinking"
          ? "radial-gradient(circle, rgba(96,165,250,0.26) 0%, rgba(34,211,238,0.10) 45%, rgba(7,9,13,0) 72%)"
          : "radial-gradient(circle, rgba(34,211,238,0.16) 0%, rgba(59,130,246,0.06) 44%, rgba(7,9,13,0) 72%)";

  const content = (
    <div
      className={`relative flex items-center justify-center select-none ${SIZE_CLASS[size]}`}
      style={{ background: glowBg }}
    >
      <svg
        viewBox="0 0 200 200"
        className="h-full w-full overflow-visible"
        aria-hidden="true"
      >
        <defs>
          <radialGradient id={`orbit-nucleus-${size}`} cx="50%" cy="50%" r="50%">
            <stop offset="0%" stopColor={state === "idle" ? "#67e8f9" : "#e0f2fe"} stopOpacity="0.95" />
            <stop offset="48%" stopColor={accentStroke} stopOpacity="0.55" />
            <stop offset="100%" stopColor="#1e3a8a" stopOpacity="0.06" />
          </radialGradient>
        </defs>

        {/* Static hairline calibration track */}
        <circle
          cx="100"
          cy="100"
          r="90"
          fill="none"
          stroke="rgba(148,163,184,0.14)"
          strokeWidth={isMini ? "2" : "1"}
        />

        {/* Subtle tick marks on hero/compact */}
        {!isMini &&
          Array.from({ length: 12 }).map((_, i) => {
            const angle = (i * 30 * Math.PI) / 180;
            const r1 = i % 3 === 0 ? 84 : 86;
            const r2 = 90;
            return (
              <line
                key={i}
                x1={100 + r1 * Math.cos(angle)}
                y1={100 + r1 * Math.sin(angle)}
                x2={100 + r2 * Math.cos(angle)}
                y2={100 + r2 * Math.sin(angle)}
                stroke={i % 3 === 0 ? "rgba(34,211,238,0.42)" : "rgba(148,163,184,0.22)"}
                strokeWidth="1"
              />
            );
          })}

        {/* Rotating outer arc */}
        <g className={outerSpinClass} style={{ transformOrigin: "100px 100px" }}>
          <circle
            cx="100"
            cy="100"
            r="74"
            fill="none"
            stroke={accentStroke}
            strokeOpacity={state === "idle" ? "0.45" : "0.82"}
            strokeWidth={isMini ? "3.5" : "1.6"}
            strokeDasharray={state === "thinking" ? "64 38 28 38" : "120 82 54 110"}
            strokeLinecap="round"
          />
          {!isMini && (
            <circle cx="174" cy="100" r="2.5" fill="#67e8f9" fillOpacity={state === "idle" ? "0.65" : "1"} />
          )}
        </g>

        {/* Counter-rotating inner telemetry ring */}
        <g className={innerSpinClass} style={{ transformOrigin: "100px 100px" }}>
          <circle
            cx="100"
            cy="100"
            r="56"
            fill="none"
            stroke={state === "thinking" ? "#22d3ee" : "#3b82f6"}
            strokeOpacity={state === "idle" ? "0.32" : "0.65"}
            strokeWidth={isMini ? "2.5" : "1.2"}
            strokeDasharray={state === "speaking" ? "26 16 14 16" : "44 28 18 28"}
            strokeLinecap="round"
          />
        </g>

        {/* Breathing central iris */}
        <g className={coreAnimClass} style={{ transformOrigin: "100px 100px" }}>
          <circle
            cx="100"
            cy="100"
            r={state === "listening" ? 34 : state === "speaking" ? 32 : 28}
            fill={`url(#orbit-nucleus-${size})`}
            stroke="rgba(103,232,249,0.45)"
            strokeWidth={isMini ? "2.5" : "1.1"}
          />
          <circle
            cx="100"
            cy="100"
            r={isHero ? 10 : isMini ? 14 : 9}
            fill="#e0f2fe"
            fillOpacity={state === "idle" ? "0.75" : "0.95"}
          />
        </g>
      </svg>
    </div>
  );

  if (onClick) {
    return (
      <button
        type="button"
        onClick={onClick}
        aria-label={ariaLabel ?? `ORBIT core (${STATE_LABELS[state]})`}
        className="group relative rounded-full transition-transform duration-200 hover:scale-[1.03] active:scale-[0.98] focus-visible:outline-none focus-visible:ring-2 focus-visible:ring-cyan-400/70 focus-visible:ring-offset-2 focus-visible:ring-offset-[#07090d]"
      >
        {content}
      </button>
    );
  }

  return (
    <div role="img" aria-label={ariaLabel ?? `ORBIT core is ${STATE_LABELS[state].toLowerCase()}`}>
      {content}
    </div>
  );
}
