declare module "host/system" {
  export function platformInfo(): { os: string; engine: string; pid: number };
  export function fibonacci(n: number): number;
  export function pingHost(message: string): Promise<{ reply: string; ok: boolean }>;
}
