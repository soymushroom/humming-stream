export type PcmState = {
  state: "connecting" | "subscribed" | "receiving" | "recovering" | "stopped" | "error";
  message?: string;
  attempt?: number;
  maxAttempts?: number;
  position?: string;
};

export function decodePcm(buffer: ArrayBuffer): { start: bigint; samples: Float32Array };

export class PcmClient {
  constructor(options?: {
    url?: string;
    capacityFrames?: number;
    workletUrl?: string | URL;
    onState?: (state: PcmState) => void;
  });
  start(): Promise<void>;
  stop(): Promise<void>;
}
