// Minimal ambient types for Node.js built-ins used by bridge/ without adding @types/node.
declare const process: {
  readonly execPath: string
  readonly platform: string
  readonly arch: string
  readonly pid: number
  cwd(): string
  chdir(folder: string): void
  readonly argv: string[]
  readonly env: Record<string, string | undefined>
  readonly stdin: import('node:stream').Readable
  readonly stdout: import('node:stream').Writable
  readonly stderr: import('node:stream').Writable
  exit(code?: number): never
  kill(pid: number, signal?: string | number): boolean
  // Missing on Windows.
  getuid?(): number
  on(event: string, listener: (...args: unknown[]) => void): unknown
}

declare function setImmediate(callback: () => void): unknown

declare class Buffer extends Uint8Array {
  static concat(list: readonly Uint8Array[]): Buffer
  static from(value: string, encoding?: string): Buffer
  toString(encoding?: string): string
}

declare module 'node:events' {
  export class EventEmitter {
    on(event: string, listener: (...args: any[]) => void): this
    once(event: string, listener: (...args: any[]) => void): this
    off(event: string, listener: (...args: any[]) => void): this
    emit(event: string, ...args: any[]): boolean
  }
}

declare module 'node:stream' {
  import type { EventEmitter } from 'node:events'
  export class Readable extends EventEmitter {
    setEncoding(encoding: string): this
    destroy(): this
  }
  export class Writable extends EventEmitter {
    write(chunk: string | Uint8Array): boolean
    end(chunk?: string | Uint8Array): this
    destroy(): this
    readonly destroyed: boolean
  }
}

declare module 'node:child_process' {
  import type { EventEmitter } from 'node:events'
  import type { Readable, Writable } from 'node:stream'

  export interface ChildProcess extends EventEmitter {
    readonly pid?: number
    readonly stdin: Writable | null
    readonly stdout: Readable | null
    readonly stderr: Readable | null
    readonly exitCode: number | null
    readonly signalCode: string | null
    readonly killed: boolean
    kill(signal?: string | number): boolean
  }

  export interface SpawnOptions {
    cwd?: string
    env?: Record<string, string | undefined>
    stdio?: 'pipe' | 'ignore' | Array<'pipe' | 'ignore' | 'inherit'>
    windowsHide?: boolean
  }

  export function spawn(command: string, args?: readonly string[], options?: SpawnOptions): ChildProcess
}

declare module 'node:crypto' {
  export function randomBytes(size: number): Buffer
  export function randomUUID(): string
}

declare module 'node:fs' {
  export function openSync(path: string, flags: string): number
  export function readSync(fd: number, buffer: Uint8Array, offset: number, length: number, position: number): number
  export function closeSync(fd: number): void
  export function copyFileSync(from: string, to: string): void
  export function existsSync(path: string): boolean
  export const constants: { readonly X_OK: number }
  export function accessSync(path: string, mode?: number): void
  export function statSync(path: string): { isFile(): boolean; isDirectory(): boolean }
  export function chmodSync(path: string, mode: number): void
  export function realpathSync(path: string): string
  export function lstatSync(path: string): { isDirectory(): boolean; readonly uid: number }
  export function cpSync(from: string, to: string, options?: { recursive?: boolean }): void
  export function symlinkSync(target: string, path: string, type?: 'dir' | 'file' | 'junction'): void
  export function readFileSync(path: string, encoding: 'utf8'): string
  export function writeFileSync(path: string, data: string, encoding?: 'utf8'): void
  export function mkdirSync(path: string, options?: { recursive?: boolean }): string | undefined
  export function mkdtempSync(prefix: string): string
  export function readdirSync(path: string): string[]
  export function rmSync(
    path: string,
    options?: { recursive?: boolean; force?: boolean; maxRetries?: number; retryDelay?: number },
  ): void
}

declare module 'node:http' {
  import type { EventEmitter } from 'node:events'
  import type { Readable, Writable } from 'node:stream'

  export interface IncomingMessage extends Readable {
    readonly method?: string
    readonly url?: string
    readonly headers: Record<string, string | string[] | undefined>
  }

  export interface ServerResponse extends Writable {
    statusCode: number
    setHeader(name: string, value: string): void
    writeHead(statusCode: number, headers?: Record<string, string>): this
  }

  export interface AddressInfo {
    address: string
    port: number
  }

  export interface Server extends EventEmitter {
    listen(port: number, hostname?: string, listeningListener?: () => void): this
    close(callback?: (err?: Error) => void): this
    address(): AddressInfo | string | null
  }

  export function createServer(
    listener: (req: IncomingMessage, res: ServerResponse) => void,
  ): Server
}

declare module 'node:module' {
  export function createRequire(from: string): { resolve(id: string): string }
}

declare module 'node:net' {
  import type { EventEmitter } from 'node:events'
  import type { Readable, Writable } from 'node:stream'

  export interface Socket extends Readable, Writable {
    readonly destroyed: boolean
    end(chunk?: string | Uint8Array): this
    destroy(): this
    resetAndDestroy(): this
  }

  export interface AddressInfo {
    address: string
    port: number
  }

  export interface Server extends EventEmitter {
    listen(port: number, hostname?: string, listeningListener?: () => void): this
    close(callback?: (err?: Error) => void): this
    address(): AddressInfo | string | null
  }

  export function createServer(listener?: (socket: Socket) => void): Server
  export function createConnection(options: { host: string; port: number }, listener?: () => void): Socket
}

declare module 'node:os' {
  export function tmpdir(): string
}

declare module 'node:path' {
  export const delimiter: string
  export function dirname(p: string): string
  export function isAbsolute(p: string): boolean
  export function join(...paths: string[]): string
  export function resolve(...paths: string[]): string
}

declare module 'node:readline' {
  import type { EventEmitter } from 'node:events'
  import type { Readable } from 'node:stream'

  export interface Interface extends EventEmitter {
    close(): void
  }

  export function createInterface(options: { input: Readable; crlfDelay?: number }): Interface
}

declare module 'node:url' {
  export function fileURLToPath(url: string | URL): string
}

declare module 'node:test' {
  export function test(
    name: string,
    fn: () => void | Promise<void>,
  ): void
  export function test(
    name: string,
    options: { timeout?: number; skip?: boolean },
    fn: () => void | Promise<void>,
  ): void
}

declare module 'node:assert/strict' {
  const assert: {
    ok(value: unknown, message?: string): asserts value
    equal<T>(actual: unknown, expected: T, message?: string): asserts actual is T
    notEqual(actual: unknown, expected: unknown, message?: string): void
    deepEqual<T>(actual: unknown, expected: T, message?: string): asserts actual is T
    match(value: string, regExp: RegExp, message?: string): void
    doesNotMatch(value: string, regExp: RegExp, message?: string): void
    rejects(fn: Promise<unknown> | (() => Promise<unknown>), error?: RegExp | ((err: unknown) => boolean)): Promise<void>
    throws(fn: () => unknown, error?: RegExp | ((err: unknown) => boolean)): void
  }
  export default assert
}
