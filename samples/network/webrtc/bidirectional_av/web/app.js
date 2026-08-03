import { MjpegReassembler, encodeChunk, MAX_FRAME_SIZE, PAYLOAD_SIZE } from './protocol.mjs';
import { MqttWebSocket } from './mqtt.mjs';

const DEFAULT_BROKER = 'wss://broker.emqx.io:8084/mqtt';
const DEFAULT_ROOM = 'webrtc/arcs-evb-202603-test01';
const DEFAULT_ICE_SERVERS = [{
  urls: 'turn:192.168.32.138:3478?transport=udp',
  username: 'webrtc',
  credential: 'webrtc-pass',
}];
const FRAME_INTERVAL_MS = 200;
const BUFFER_HIGH_WATERMARK = 64 * 1024;
const BUFFER_LOW_WATERMARK = 16 * 1024;

const $ = (id) => document.getElementById(id);
const brokerInput = $('broker');
const roomInput = $('room');
const cameraToggle = $('camera');
const micToggle = $('microphone');
const connectButton = $('connect');
const disconnectButton = $('disconnect');
const statusText = $('status');
const localVideo = $('local-video');
const remoteImage = $('remote-image');
const boardFps = $('board-fps');
const remoteAudio = $('remote-audio');
const stats = {
  txFrames: $('tx-frames'), txBytes: $('tx-bytes'), txSkipped: $('tx-skipped'),
  rxFrames: $('rx-frames'), rxBytes: $('rx-bytes'), rxInvalid: $('rx-invalid'), rxDropped: $('rx-dropped'),
  audioTx: $('audio-tx'), audioRx: $('audio-rx'), connection: $('connection'), buffered: $('buffered'),
};

brokerInput.value = DEFAULT_BROKER;
roomInput.value = DEFAULT_ROOM;
let mqtt = null;
let pc = null;
let dataChannel = null;
let mediaStream = null;
let cameraTimer = null;
let statsTimer = null;
let retryTimer = null;
let stopping = false;
let connecting = false;
let offerId = 0;
let frameId = 0;
let sendBusy = false;
let currentObjectUrl = null;
let rxFpsLastFrames = 0;
let rxFpsLastTimestamp = performance.now();
const reassembler = new MjpegReassembler();
const counters = { txFrames: 0, txBytes: 0, txSkipped: 0, rxFrames: 0, rxBytes: 0, txAudio: 0, rxAudio: 0 };

function setStatus(message, state = '') {
  statusText.textContent = message;
  statusText.dataset.state = state;
}

function setConnectedControls(connected) {
  connectButton.disabled = connected || connecting;
  disconnectButton.disabled = !connected && !connecting;
  brokerInput.disabled = connected || connecting;
  roomInput.disabled = connected || connecting;
  cameraToggle.disabled = connected || connecting;
  micToggle.disabled = connected || connecting;
}

function normalizeBroker(value) {
  let url = value.trim();
  if (!url) url = DEFAULT_BROKER;
  if (url.startsWith('mqtts://')) url = `wss://${url.slice(8).replace(/:8883(?=\/|$)/, ':8084')}`;
  if (url.startsWith('mqtt://')) url = `ws://${url.slice(7).replace(/:1883(?=\/|$)/, ':8083')}`;
  if (!/^wss?:\/\//.test(url)) url = `wss://${url}`;
  return url;
}

function normalizeRoom(value) {
  const room = value.trim().replace(/^\/+|\/+$/g, '');
  if (!room || room.includes('..') || /[+#\u0000-\u001f]/.test(room)) {
    throw new Error('Room must be a non-empty MQTT path without wildcards');
  }
  return `/${room}`;
}

async function getMedia() {
  if (mediaStream) return mediaStream;
  const constraints = {
    video: cameraToggle.checked
      ? { width: { ideal: 320, max: 320 }, height: { ideal: 240, max: 240 }, frameRate: { ideal: 5, max: 10 } }
      : false,
    audio: micToggle.checked
      ? {
          channelCount: { ideal: 1 }, sampleRate: { ideal: 8000 },
          echoCancellation: false, noiseSuppression: false, autoGainControl: false,
        }
      : false,
  };
  if (!constraints.video && !constraints.audio) {
    mediaStream = new MediaStream();
    return mediaStream;
  }
  try {
    mediaStream = await navigator.mediaDevices.getUserMedia(constraints);
  } catch (error) {
    mediaStream = await navigator.mediaDevices.getUserMedia({
      video: constraints.video ? true : false,
      audio: constraints.audio,
    });
  }
  localVideo.srcObject = mediaStream;
  await localVideo.play().catch(() => {});
  return mediaStream;
}

function waitForIceGathering(connection) {
  if (connection.iceGatheringState === 'complete') return Promise.resolve();
  return new Promise((resolve) => {
    const timeout = setTimeout(resolve, 5000);
    connection.addEventListener('icegatheringstatechange', () => {
      if (connection.iceGatheringState === 'complete') {
        clearTimeout(timeout);
        resolve();
      }
    });
  });
}

function publishRpc(method, params = undefined) {
  const request = { jsonrpc: '2.0', id: ++offerId, method };
  if (params !== undefined) request.params = params;
  mqtt.publish(`${normalizeRoom(roomInput.value)}/invoke`, JSON.stringify(request));
  return request.id;
}

async function handleSignal(_topic, payload) {
  let message;
  let connection;
  try {
    message = JSON.parse(new TextDecoder().decode(payload));
  } catch {
    setStatus('Invalid signaling JSON', 'error');
    return;
  }
  if (message.error) {
    setStatus(`Device signaling error: ${message.error.message || 'unknown error'}`, 'error');
    return;
  }
  if (typeof message.result !== 'string' || !message.result.includes('v=0')) return;
  connection = pc;
  if (!connection || stopping) return;
  try {
    if (connection.signalingState !== 'stable' && connection.signalingState !== 'have-local-offer') return;
    await connection.setRemoteDescription({ type: 'offer', sdp: message.result });
    if (pc !== connection || stopping) return;
    const answer = await connection.createAnswer();
    await connection.setLocalDescription(answer);
    await waitForIceGathering(connection);
    if (pc !== connection || stopping) return;
    publishRpc('answer', connection.localDescription.sdp);
    setStatus('Answer sent; waiting for media', 'connecting');
  } catch (error) {
    setStatus(`WebRTC negotiation failed: ${error.message}`, 'error');
    scheduleRetry();
  }
}

function setRemoteJpeg(data) {
  const blob = new Blob([data], { type: 'image/jpeg' });
  const nextUrl = URL.createObjectURL(blob);
  const previousUrl = currentObjectUrl;
  currentObjectUrl = nextUrl;
  remoteImage.onload = () => {
    if (previousUrl) URL.revokeObjectURL(previousUrl);
  };
  remoteImage.src = nextUrl;
}

async function handleDataMessage(event) {
  let data = event.data;
  if (data instanceof Blob) data = await data.arrayBuffer();
  if (!(data instanceof ArrayBuffer) && !ArrayBuffer.isView(data)) return;
  const result = reassembler.push(data);
  if (result.status === 'complete') {
    counters.rxFrames += 1;
    counters.rxBytes += result.data.byteLength;
    setRemoteJpeg(result.data);
  }
  stats.rxInvalid.textContent = String(reassembler.invalid);
  stats.rxDropped.textContent = String(reassembler.dropped);
}

function waitForBufferedLow(channel) {
  if (channel.bufferedAmount <= BUFFER_HIGH_WATERMARK) return Promise.resolve(true);
  return new Promise((resolve) => {
    let done = false;
    const finish = (value) => {
      if (done) return;
      done = true;
      clearTimeout(timeout);
      channel.removeEventListener('bufferedamountlow', onLow);
      resolve(value);
    };
    const onLow = () => finish(true);
    const timeout = setTimeout(() => finish(channel.bufferedAmount <= BUFFER_HIGH_WATERMARK), 150);
    channel.bufferedAmountLowThreshold = BUFFER_LOW_WATERMARK;
    channel.addEventListener('bufferedamountlow', onLow);
  });
}

function captureJpeg() {
  const videoTrack = mediaStream?.getVideoTracks()[0];
  if (!videoTrack || !videoTrack.enabled || localVideo.readyState < HTMLMediaElement.HAVE_CURRENT_DATA) return null;
  const canvas = captureJpeg.canvas || (captureJpeg.canvas = document.createElement('canvas'));
  canvas.width = 320;
  canvas.height = 240;
  const context = canvas.getContext('2d', { alpha: false });
  context.drawImage(localVideo, 0, 0, canvas.width, canvas.height);
  return new Promise((resolve) => canvas.toBlob(resolve, 'image/jpeg', 0.72));
}

async function sendCameraFrame() {
  if (sendBusy || !dataChannel || dataChannel.readyState !== 'open') return;
  if (dataChannel.bufferedAmount > BUFFER_HIGH_WATERMARK) {
    counters.txSkipped += 1;
    return;
  }
  sendBusy = true;
  try {
    const blob = await captureJpeg();
    if (!blob) return;
    if (blob.size > MAX_FRAME_SIZE) {
      counters.txSkipped += 1;
      return;
    }
    const bytes = new Uint8Array(await blob.arrayBuffer());
    const id = frameId = (frameId + 1) >>> 0;
    let sentAll = true;
    for (let offset = 0; offset < bytes.length; offset += PAYLOAD_SIZE) {
      if (dataChannel.readyState !== 'open') {
        sentAll = false;
        break;
      }
      if (!(await waitForBufferedLow(dataChannel))) {
        counters.txSkipped += 1;
        sentAll = false;
        break;
      }
      const end = Math.min(offset + PAYLOAD_SIZE, bytes.length);
      const flags = (offset === 0 ? 1 : 0) | (end === bytes.length ? 2 : 0);
      dataChannel.send(encodeChunk({ frameId: id, frameSize: bytes.length, offset, payload: bytes.slice(offset, end), flags }));
      counters.txBytes += end - offset;
    }
    if (dataChannel.readyState === 'open' && sentAll) counters.txFrames += 1;
  } catch (error) {
    setStatus(`Camera send failed: ${error.message}`, 'error');
  } finally {
    sendBusy = false;
  }
}

function startMediaLoops() {
  clearInterval(cameraTimer);
  clearInterval(statsTimer);
  rxFpsLastFrames = counters.rxFrames;
  rxFpsLastTimestamp = performance.now();
  boardFps.textContent = '0.0 FPS';
  cameraTimer = setInterval(sendCameraFrame, FRAME_INTERVAL_MS);
  statsTimer = setInterval(updateStats, 1000);
}

async function updateStats() {
  const now = performance.now();
  const elapsedSeconds = (now - rxFpsLastTimestamp) / 1000;
  const receivedFrames = counters.rxFrames - rxFpsLastFrames;
  boardFps.textContent = `${(receivedFrames / elapsedSeconds).toFixed(1)} FPS`;
  rxFpsLastFrames = counters.rxFrames;
  rxFpsLastTimestamp = now;
  stats.txFrames.textContent = String(counters.txFrames);
  stats.txBytes.textContent = String(counters.txBytes);
  stats.txSkipped.textContent = String(counters.txSkipped);
  stats.rxFrames.textContent = String(counters.rxFrames);
  stats.rxBytes.textContent = String(counters.rxBytes);
  stats.rxInvalid.textContent = String(reassembler.invalid);
  stats.rxDropped.textContent = String(reassembler.dropped);
  stats.buffered.textContent = dataChannel ? `${dataChannel.bufferedAmount} B` : '0 B';
  if (!pc) return;
  try {
    const report = await pc.getStats();
    let audioTx = 0;
    let audioRx = 0;
    for (const item of report.values()) {
      if (item.type === 'outbound-rtp' && item.kind === 'audio') audioTx += item.bytesSent || 0;
      if (item.type === 'inbound-rtp' && item.kind === 'audio') audioRx += item.bytesReceived || 0;
    }
    counters.txAudio = audioTx;
    counters.rxAudio = audioRx;
    stats.audioTx.textContent = `${audioTx} B`;
    stats.audioRx.textContent = `${audioRx} B`;
  } catch {
    // The connection may be closing while stats are collected.
  }
}

function configureDataChannel(channel, connection) {
  if (pc !== connection) {
    channel.close();
    return;
  }
  dataChannel = channel;
  channel.binaryType = 'arraybuffer';
  channel.bufferedAmountLowThreshold = BUFFER_LOW_WATERMARK;
  channel.onmessage = (event) => {
    if (pc === connection && dataChannel === channel) handleDataMessage(event);
  };
  channel.onopen = () => {
    if (pc === connection && dataChannel === channel) {
      setStatus('Connected; media channel open', 'connected');
    }
  };
  channel.onclose = () => {
    if (pc === connection && dataChannel === channel) {
      setStatus('Connected; media channel closed', 'error');
    }
  };
}

function configurePeerConnection() {
  const connection = new RTCPeerConnection({
    iceServers: DEFAULT_ICE_SERVERS,
  });
  pc = connection;
  configureDataChannel(connection.createDataChannel('libpeer'), connection);
  const audioTrack = mediaStream?.getAudioTracks()[0];
  if (audioTrack) {
    audioTrack.enabled = micToggle.checked;
    connection.addTrack(audioTrack, mediaStream);
  } else {
    connection.addTransceiver('audio', { direction: 'recvonly' });
  }
  connection.ondatachannel = (event) => configureDataChannel(event.channel, connection);
  connection.ontrack = (event) => {
    if (pc !== connection || event.track.kind !== 'audio') return;
    remoteAudio.srcObject = event.streams[0] || new MediaStream([event.track]);
    remoteAudio.play().catch(() => setStatus('Click the audio control to start remote audio', 'connecting'));
  };
  connection.onconnectionstatechange = () => {
    if (pc !== connection) return;
    stats.connection.textContent = connection.connectionState;
    setStatus(`PeerConnection ${connection.connectionState}`, connection.connectionState === 'connected' ? 'connected' : 'connecting');
    if (['failed', 'disconnected'].includes(connection.connectionState) && !stopping) scheduleRetry();
  };
  connection.oniceconnectionstatechange = () => {
    if (pc === connection && connection.iceConnectionState === 'failed' && !stopping) scheduleRetry();
  };
}

function closeSession({ keepMedia = true } = {}) {
  clearInterval(cameraTimer);
  clearInterval(statsTimer);
  cameraTimer = null;
  statsTimer = null;
  dataChannel?.close();
  dataChannel = null;
  pc?.close();
  pc = null;
  if (mqtt?.connected) {
    try {
      const closeRequest = { jsonrpc: '2.0', id: ++offerId, method: 'close' };
      mqtt.publish(`${normalizeRoom(roomInput.value)}/invoke`, JSON.stringify(closeRequest));
    } catch {
      // The broker may already be closing during a retry.
    }
  }
  mqtt?.close();
  mqtt = null;
  reassembler.reset();
  sendBusy = false;
  rxFpsLastFrames = counters.rxFrames;
  rxFpsLastTimestamp = performance.now();
  boardFps.textContent = '0.0 FPS';
  if (!keepMedia && mediaStream) {
    mediaStream.getTracks().forEach((track) => track.stop());
    mediaStream = null;
    localVideo.srcObject = null;
  }
  if (!keepMedia && currentObjectUrl) {
    URL.revokeObjectURL(currentObjectUrl);
    currentObjectUrl = null;
    remoteImage.removeAttribute('src');
  }
}

function scheduleRetry() {
  if (retryTimer || stopping) return;
  setStatus('Connection lost; retrying in 2 seconds', 'error');
  closeSession();
  retryTimer = setTimeout(() => {
    retryTimer = null;
    startSession().catch((error) => {
      setStatus(error.message, 'error');
      scheduleRetry();
    });
  }, 2000);
}

async function startSession() {
  if (connecting || stopping) return;
  connecting = true;
  setConnectedControls(false);
  setStatus('Requesting camera and microphone', 'connecting');
  try {
    await getMedia();
    configurePeerConnection();
    const room = normalizeRoom(roomInput.value);
    mqtt = new MqttWebSocket(normalizeBroker(brokerInput.value));
    const signalingClient = mqtt;
    mqtt.onPublish(handleSignal);
    mqtt.onDisconnect(() => {
      if (mqtt === signalingClient && !stopping) scheduleRetry();
    });
    await mqtt.connect();
    await mqtt.subscribe(`${room}/result`);
    publishRpc('offer');
    startMediaLoops();
    setStatus('Offer requested; waiting for board', 'connecting');
  } catch (error) {
    closeSession();
    throw error;
  } finally {
    connecting = false;
    setConnectedControls(Boolean(pc));
  }
}

function disconnect() {
  stopping = true;
  clearTimeout(retryTimer);
  retryTimer = null;
  closeSession({ keepMedia: false });
  stopping = false;
  setConnectedControls(false);
  stats.connection.textContent = 'closed';
  setStatus('Disconnected', '');
}

cameraToggle.addEventListener('change', () => {
  const track = mediaStream?.getVideoTracks()[0];
  if (track) track.enabled = cameraToggle.checked;
});
micToggle.addEventListener('change', () => {
  const track = mediaStream?.getAudioTracks()[0];
  if (track) track.enabled = micToggle.checked;
});
connectButton.addEventListener('click', () => {
  stopping = false;
  remoteAudio.play().catch(() => {});
  startSession().catch((error) => setStatus(error.message, 'error'));
});
disconnectButton.addEventListener('click', disconnect);
window.addEventListener('beforeunload', () => closeSession({ keepMedia: false }));
setConnectedControls(false);
