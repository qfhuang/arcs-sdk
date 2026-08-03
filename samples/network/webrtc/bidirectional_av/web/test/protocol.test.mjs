import test from 'node:test';
import assert from 'node:assert/strict';
import { readFileSync } from 'node:fs';
import {
  END, HEADER_SIZE, MAX_FRAME_SIZE, PAYLOAD_SIZE, START,
  MjpegReassembler, decodeChunk, encodeChunk,
} from '../protocol.mjs';

const sharedVectorHex = readFileSync(
  new URL('../../tests/vectors/single-frame.hex', import.meta.url), 'utf8',
).trim();
const sharedVector = Uint8Array.from(
  sharedVectorHex.match(/../g).map((value) => Number.parseInt(value, 16)),
);

const jpeg = (length = 2048) => {
  const bytes = new Uint8Array(length);
  bytes[0] = 0xff;
  bytes[1] = 0xd8;
  bytes[length - 2] = 0xff;
  bytes[length - 1] = 0xd9;
  for (let index = 2; index < length - 2; index += 1) bytes[index] = index & 0xff;
  return bytes;
};

function chunksFor(data, frameId = 7) {
  const chunks = [];
  for (let offset = 0; offset < data.length; offset += PAYLOAD_SIZE) {
    const end = Math.min(offset + PAYLOAD_SIZE, data.length);
    chunks.push(encodeChunk({
      frameId,
      frameSize: data.length,
      offset,
      payload: data.slice(offset, end),
      flags: (offset === 0 ? START : 0) | (end === data.length ? END : 0),
    }));
  }
  return chunks;
}

test('uses the shared C/JS network-order vector', () => {
  const payload = Uint8Array.of(0xff, 0xd8, 0x11, 0xff, 0xd9);
  const message = encodeChunk({
    frameId: 0x01020304, frameSize: payload.length, offset: 0,
    payload, flags: START | END,
  });
  assert.equal(message.byteLength, HEADER_SIZE + payload.length);
  assert.deepEqual(message, sharedVector);
  const decoded = decodeChunk(sharedVector);
  assert.equal(decoded.frameId, 0x01020304);
  assert.equal(decoded.frameSize, payload.length);
  assert.equal(decoded.offset, 0);
  assert.equal(decoded.payloadSize, payload.length);
  assert.equal(decoded.flags, START | END);
  assert.deepEqual(decoded.payload, payload);
});

test('reassembles contiguous chunks and rejects out-of-order input', () => {
  const data = jpeg();
  const chunks = chunksFor(data);
  const reassembler = new MjpegReassembler();
  assert.equal(reassembler.push(chunks[0]).status, 'partial');
  assert.equal(reassembler.push(chunks[1]).status, 'partial');
  const result = reassembler.push(chunks[2]);
  assert.equal(result.status, 'complete');
  assert.deepEqual(result.data, data);
  assert.equal(result.frameId, 7);

  const outOfOrder = new MjpegReassembler();
  assert.equal(outOfOrder.push(chunks[1]).status, 'invalid');
});

test('keeps the newest frame and never completes a frame with a missing chunk', () => {
  const oldChunks = chunksFor(jpeg(1500), 10);
  const newChunks = chunksFor(jpeg(1500), 11);
  const reassembler = new MjpegReassembler();
  assert.equal(reassembler.push(oldChunks[0]).status, 'partial');
  assert.equal(reassembler.push(newChunks[0]).status, 'partial');
  assert.equal(reassembler.push(oldChunks[1]).status, 'stale');
  assert.equal(reassembler.push(newChunks[1]).status, 'complete');

  const missing = new MjpegReassembler();
  const threeChunks = chunksFor(jpeg(2048), 30);
  assert.equal(missing.push(threeChunks[0]).status, 'partial');
  assert.equal(missing.push(threeChunks[2]).status, 'invalid');
});

test('rejects malformed chunks without allocating unbounded frames', () => {
  const valid = encodeChunk({ frameId: 1, frameSize: 4, offset: 0, payload: Uint8Array.of(0xff, 0xd8, 0xff, 0xd9), flags: START | END });
  const cases = [];
  const badVersion = valid.slice();
  badVersion[4] = 2;
  cases.push(badVersion);
  const badHeader = valid.slice();
  new DataView(badHeader.buffer).setUint16(6, 23, false);
  cases.push(badHeader);
  const badLength = valid.slice(0, -1);
  cases.push(badLength);
  const badOffset = valid.slice();
  new DataView(badOffset.buffer).setUint32(16, 4, false);
  cases.push(badOffset);
  const badReserved = valid.slice();
  new DataView(badReserved.buffer).setUint16(22, 1, false);
  cases.push(badReserved);
  const missingStart = valid.slice();
  missingStart[5] &= ~START;
  cases.push(missingStart);
  const missingEnd = valid.slice();
  missingEnd[5] &= ~END;
  cases.push(missingEnd);
  for (const input of cases) assert.throws(() => decodeChunk(input));

  assert.throws(() => encodeChunk({ frameId: 1, frameSize: MAX_FRAME_SIZE + 1, offset: 0, payload: Uint8Array.of(1), flags: START }));
  assert.throws(() => encodeChunk({ frameId: 1, frameSize: 1, offset: 0, payload: new Uint8Array(PAYLOAD_SIZE + 1), flags: START }));
  assert.throws(() => encodeChunk({ frameId: 1, frameSize: 1, offset: 0, payload: Uint8Array.of(1), flags: START | END | 0x80 }));
});

test('drops a complete frame with invalid SOI or EOI markers', () => {
  const data = jpeg(1000);
  data[0] = 0;
  const reassembler = new MjpegReassembler();
  const reassemblerChunks = chunksFor(data, 22);
  let result;
  for (const chunk of reassemblerChunks) result = reassembler.push(chunk);
  assert.equal(result.status, 'invalid');
  assert.equal(reassembler.invalid, 1);
});
