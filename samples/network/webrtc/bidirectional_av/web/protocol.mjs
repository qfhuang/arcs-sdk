export const MAGIC = new Uint8Array([0x4d, 0x4a, 0x50, 0x47]);
export const VERSION = 1;
export const START = 1;
export const END = 2;
export const HEADER_SIZE = 24;
export const PAYLOAD_SIZE = 960;
export const MAX_FRAME_SIZE = 96 * 1024;

function assertInteger(value, name) {
  if (!Number.isInteger(value) || value < 0) {
    throw new RangeError(`${name} must be a non-negative integer`);
  }
}

export function encodeChunk({ frameId, frameSize, offset, payload, flags = 0 }) {
  assertInteger(frameId, 'frameId');
  assertInteger(frameSize, 'frameSize');
  assertInteger(offset, 'offset');
  assertInteger(flags, 'flags');
  if ((flags & ~(START | END)) !== 0) {
    throw new RangeError('flags contain unsupported bits');
  }
  if (frameId > 0xffffffff || frameSize > MAX_FRAME_SIZE || frameSize === 0) {
    throw new RangeError('frame value is out of range');
  }
  if (!(payload instanceof Uint8Array)) {
    payload = new Uint8Array(payload);
  }
  if (payload.byteLength === 0 || payload.byteLength > PAYLOAD_SIZE) {
    throw new RangeError('payload size is out of range');
  }
  if (offset + payload.byteLength > frameSize) {
    throw new RangeError('payload exceeds frame');
  }
  if (((flags & START) !== 0) !== (offset === 0)) {
    throw new RangeError('START flag must match the first frame chunk');
  }
  if (((flags & END) !== 0) !== (offset + payload.byteLength === frameSize)) {
    throw new RangeError('END flag must match the final frame chunk');
  }

  const message = new Uint8Array(HEADER_SIZE + payload.byteLength);
  const view = new DataView(message.buffer);
  message.set(MAGIC, 0);
  view.setUint8(4, VERSION);
  view.setUint8(5, flags & (START | END));
  view.setUint16(6, HEADER_SIZE, false);
  view.setUint32(8, frameId, false);
  view.setUint32(12, frameSize, false);
  view.setUint32(16, offset, false);
  view.setUint16(20, payload.byteLength, false);
  view.setUint16(22, 0, false);
  message.set(payload, HEADER_SIZE);
  return message;
}

export function decodeChunk(input) {
  const bytes = input instanceof Uint8Array ? input : new Uint8Array(input);
  if (bytes.byteLength < HEADER_SIZE) throw new Error('chunk is shorter than header');
  if (!MAGIC.every((value, index) => bytes[index] === value)) throw new Error('invalid magic');
  const view = new DataView(bytes.buffer, bytes.byteOffset, bytes.byteLength);
  const version = view.getUint8(4);
  if (version !== VERSION) throw new Error('unsupported version');
  const flags = view.getUint8(5);
  if ((flags & ~(START | END)) !== 0) throw new Error('invalid flags');
  const headerSize = view.getUint16(6, false);
  if (headerSize !== HEADER_SIZE) throw new Error('invalid header size');
  const frameId = view.getUint32(8, false);
  const frameSize = view.getUint32(12, false);
  const offset = view.getUint32(16, false);
  const payloadSize = view.getUint16(20, false);
  const reserved = view.getUint16(22, false);
  if (reserved !== 0) throw new Error('reserved field is not zero');
  if (frameSize === 0 || frameSize > MAX_FRAME_SIZE) throw new Error('frame is too large');
  if (payloadSize === 0 || payloadSize > PAYLOAD_SIZE) throw new Error('invalid payload size');
  if (bytes.byteLength !== HEADER_SIZE + payloadSize) throw new Error('chunk length mismatch');
  if (offset > frameSize || payloadSize > frameSize - offset) throw new Error('payload is outside frame');
  if (((flags & START) !== 0) !== (offset === 0)) throw new Error('START flag does not match frame boundary');
  if (((flags & END) !== 0) !== (offset + payloadSize === frameSize)) throw new Error('END flag does not match frame boundary');
  return {
    frameId,
    frameSize,
    offset,
    payloadSize,
    flags,
    payload: bytes.slice(HEADER_SIZE),
  };
}

function isNewerFrame(candidate, current) {
  if (current === null) return true;
  return candidate !== current && ((candidate - current) >>> 0) < 0x80000000;
}

export class MjpegReassembler {
  constructor() {
    this.active = null;
    this.invalid = 0;
    this.dropped = 0;
  }

  reset() {
    this.active = null;
  }

  push(input) {
    let chunk;
    try {
      chunk = decodeChunk(input);
    } catch (error) {
      this.invalid += 1;
      return { status: 'invalid', error };
    }

    if (this.active && chunk.frameId !== this.active.frameId && !isNewerFrame(chunk.frameId, this.active.frameId)) {
      this.dropped += 1;
      return { status: 'stale' };
    }
    if (!this.active || chunk.frameId !== this.active.frameId) {
      if ((chunk.flags & START) === 0) {
        this.invalid += 1;
        return { status: 'invalid', error: new Error('new frame does not start at offset zero') };
      }
      if (this.active) this.dropped += 1;
      this.active = {
        frameId: chunk.frameId,
        frameSize: chunk.frameSize,
        buffer: new Uint8Array(chunk.frameSize),
        nextOffset: 0,
      };
    }

    const frame = this.active;
    if (chunk.frameSize !== frame.frameSize || chunk.offset !== frame.nextOffset) {
      this.invalid += 1;
      this.dropped += 1;
      this.active = null;
      return { status: 'invalid', error: new Error('chunk is not the next contiguous frame segment') };
    }
    frame.buffer.set(chunk.payload, chunk.offset);
    frame.nextOffset += chunk.payloadSize;
    if ((chunk.flags & END) === 0) return { status: 'partial' };
    if (frame.nextOffset !== frame.frameSize) {
      this.invalid += 1;
      this.dropped += 1;
      this.active = null;
      return { status: 'invalid', error: new Error('frame ended before all bytes arrived') };
    }

    if (frame.buffer[0] !== 0xff || frame.buffer[1] !== 0xd8 ||
        frame.buffer[frame.frameSize - 2] !== 0xff || frame.buffer[frame.frameSize - 1] !== 0xd9) {
      this.invalid += 1;
      this.active = null;
      return { status: 'invalid', error: new Error('invalid JPEG markers') };
    }
    const result = { status: 'complete', frameId: frame.frameId, data: frame.buffer };
    this.active = null;
    return result;
  }
}
