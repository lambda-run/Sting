export type Json = null | boolean | number | string | Json[] | { [key: string]: Json };
export type ObjectJson = { [key: string]: Json };
export function object(value: unknown, label = "value"): ObjectJson {
  if (!value || typeof value !== "object" || Array.isArray(value)) throw new Error(`${label} must be an object`);
  for (const item of Object.values(value)) validate(item);
  return value as ObjectJson;
}
function validate(value: unknown): asserts value is Json {
  if (value === null || typeof value === "boolean" || typeof value === "string" || (typeof value === "number" && Number.isFinite(value))) return;
  if (Array.isArray(value)) { for (const item of value) validate(item); return; }
  if (typeof value === "object") { object(value); return; }
  throw new Error("Invalid JSON value");
}
export function text(value: unknown, fallback?: string): string {
  if (typeof value === "string") return value;
  if (value === undefined && fallback !== undefined) return fallback;
  throw new Error("Expected string");
}
export function number(value: unknown, fallback?: number): number {
  if (typeof value === "number" && Number.isFinite(value)) return value;
  if (value === undefined && fallback !== undefined) return fallback;
  throw new Error("Expected finite number");
}
export function array(value: unknown): Json[] {
  if (!Array.isArray(value)) throw new Error("Expected array");
  for (const item of value) validate(item);
  return value;
}
export function optionalText(value: unknown): string | undefined { return value === undefined || value === null ? undefined : text(value); }
export function claims(token: string): ObjectJson {
  try { return object(JSON.parse(Buffer.from(token.split(".")[1], "base64url").toString())); } catch { return {}; }
}
