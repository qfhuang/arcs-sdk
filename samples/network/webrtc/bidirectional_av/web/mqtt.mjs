const textEncoder = new TextEncoder();
const textDecoder = new TextDecoder();

function encodeLength(length) {
  const bytes = [];
  do {
    let byte = length % 128;
    length = Math.floor(length / 128);
    if (length > 0) byte |= 0x80;
    bytes.push(byte);
  } while (length > 0);
  return Uint8Array.from(bytes);
}

function encodeString(value) {
  const bytes = textEncoder.encode(value);
  const result = new Uint8Array(2 + bytes.length);
  new DataView(result.buffer).setUint16(0, bytes.length, false);
  result.set(bytes, 2);
  return result;
}

function join(parts) {
  const length = parts.reduce((sum, part) => sum + part.length, 0);
  const result = new Uint8Array(length);
  let offset = 0;
  for (const part of parts) {
    result.set(part, offset);
    offset += part.length;
  }
  return result;
}

function packet(type, body) {
  return join([Uint8Array.of(type), encodeLength(body.length), body]);
}

function nextPacket(bytes, start) {
  if (bytes.length - start < 2) return null;
  let multiplier = 1;
  let remaining = 0;
  let index = start + 1;
  for (let count = 0; count < 4; count += 1) {
    if (index >= bytes.length) return null;
    const byte = bytes[index++];
    remaining += (byte & 0x7f) * multiplier;
    if ((byte & 0x80) === 0) {
      if (bytes.length - index < remaining) return null;
      return { type: bytes[start] >> 4, flags: bytes[start] & 0x0f, start: index, end: index + remaining };
    }
    multiplier *= 128;
  }
  throw new Error('invalid MQTT remaining length');
}

export class MqttWebSocket {
  constructor(url, { clientId = `arcs-web-${crypto.randomUUID()}` } = {}) {
    this.url = url;
    this.clientId = clientId;
    this.socket = null;
    this.buffer = new Uint8Array(0);
    this.packetId = 1;
    this.connected = false;
    this.handlers = new Set();
    this.disconnectHandlers = new Set();
    this.pendingConnect = null;
    this.pendingSubscriptions = new Map();
    this.keepAlive = null;
    this.intentionalClose = false;
  }

  onPublish(handler) {
    this.handlers.add(handler);
    return () => this.handlers.delete(handler);
  }

  onDisconnect(handler) {
    this.disconnectHandlers.add(handler);
    return () => this.disconnectHandlers.delete(handler);
  }

  connect() {
    if (this.pendingConnect) return this.pendingConnect;
    this.intentionalClose = false;
    this.pendingConnect = new Promise((resolve, reject) => {
      const socket = new WebSocket(this.url, ['mqtt']);
      this.socket = socket;
      socket.binaryType = 'arraybuffer';
      socket.onopen = () => {
        const variable = join([
          encodeString('MQTT'), Uint8Array.of(4, 2), Uint8Array.of(0, 60), encodeString(this.clientId),
        ]);
        socket.send(packet(0x10, variable));
      };
      socket.onmessage = (event) => {
        if (typeof event.data === 'string') return;
        this.consume(new Uint8Array(event.data), resolve, reject);
      };
      socket.onerror = () => reject(new Error('MQTT WebSocket error'));
      socket.onclose = () => {
        const notify = !this.intentionalClose;
        this.connected = false;
        if (this.keepAlive) clearInterval(this.keepAlive);
        this.keepAlive = null;
        if (this.pendingConnect) reject(new Error('MQTT WebSocket closed'));
        this.pendingConnect = null;
        for (const pending of this.pendingSubscriptions.values()) {
          pending.reject(new Error('MQTT WebSocket closed before SUBACK'));
        }
        this.pendingSubscriptions.clear();
        if (notify) {
          for (const handler of this.disconnectHandlers) handler();
        }
      };
    }).then(() => {
      this.pendingConnect = null;
      this.keepAlive = setInterval(() => {
        if (this.socket?.readyState === WebSocket.OPEN) this.socket.send(Uint8Array.of(0xc0, 0));
      }, 30000);
    });
    return this.pendingConnect;
  }

  consume(incoming, resolve, reject) {
    const combined = new Uint8Array(this.buffer.length + incoming.length);
    combined.set(this.buffer);
    combined.set(incoming, this.buffer.length);
    this.buffer = combined;
    try {
      let cursor = 0;
      while (true) {
        const parsed = nextPacket(this.buffer, cursor);
        if (!parsed) break;
        const body = this.buffer.slice(parsed.start, parsed.end);
        cursor = parsed.end;
        if (parsed.type === 2) {
          if (body[1] !== 0) {
            reject(new Error(`MQTT CONNACK refused (${body[1] ?? 0})`));
            return;
          }
          this.connected = true;
          resolve();
        } else if (parsed.type === 9) {
          const id = new DataView(body.buffer, body.byteOffset).getUint16(0, false);
          const pending = this.pendingSubscriptions.get(id);
          if (pending) {
            this.pendingSubscriptions.delete(id);
            if (body[2] === 0x80) pending.reject(new Error('MQTT subscription refused'));
            else pending.resolve();
          }
        } else if (parsed.type === 3) {
          const view = new DataView(body.buffer, body.byteOffset);
          const topicLength = view.getUint16(0, false);
          const topic = textDecoder.decode(body.slice(2, 2 + topicLength));
          const payload = body.slice(2 + topicLength);
          for (const handler of this.handlers) handler(topic, payload);
        }
      }
      this.buffer = this.buffer.slice(cursor);
    } catch (error) {
      reject(error);
    }
  }

  subscribe(topic) {
    if (!this.connected) return Promise.reject(new Error('MQTT is not connected'));
    const id = this.packetId++;
    const body = join([Uint8Array.of(id >> 8, id & 0xff), encodeString(topic), Uint8Array.of(0)]);
    return new Promise((resolve, reject) => {
      this.pendingSubscriptions.set(id, { resolve, reject });
      this.socket.send(packet(0x82, body));
    });
  }

  publish(topic, payload) {
    if (!this.connected) throw new Error('MQTT is not connected');
    const body = join([encodeString(topic), typeof payload === 'string' ? textEncoder.encode(payload) : payload]);
    this.socket.send(packet(0x30, body));
  }

  close() {
    this.intentionalClose = true;
    if (this.socket?.readyState === WebSocket.OPEN) this.socket.send(Uint8Array.of(0xe0, 0));
    this.socket?.close();
    this.socket = null;
    this.connected = false;
  }
}
