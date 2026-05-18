/**
 * ARCS SDK AI 文档助手
 *
 * 对接 docs/AI_assistant 提供的问答接口，优先走流式事件流。
 */

const ASK_REQUEST_TIMEOUT_MS = 240000;
const UNIFIED_ERROR_MESSAGE = '连接超时';

function shouldShowAiFromUrl() {
  const params = new URLSearchParams(window.location.search);
  const value = (params.get('showAi') || '').trim().toLowerCase();
  if (!value) {
    return false;
  }
  return value === 'true' || value === 'ture';
}

function shouldEnableAssistant(config = {}) {
  return shouldShowAiFromUrl();
}

function toggleAssistantVisibility(visible) {
  const shell = document.querySelector('.docs-ai-shell');
  const rail = document.querySelector('.docs-ai-rail');
  if (shell) {
    shell.classList.toggle('docs-ai-shell-with-rail', visible);
  }
  if (rail) {
    rail.hidden = !visible;
  }
}

function deriveAssistantWidgetTemplateUrl(config = {}) {
  const explicitUrl = String(config.widgetTemplateUrl || '').trim();
  if (explicitUrl) {
    return explicitUrl;
  }

  const scriptNodes = Array.from(document.querySelectorAll('script[src]'));
  const assistantScript = scriptNodes.reverse().find(script => {
    const src = script.getAttribute('src') || '';
    return /ai-qa\.js(?:[?#].*)?$/.test(src);
  });

  if (!assistantScript) {
    return '';
  }

  try {
    const scriptUrl = new URL(assistantScript.getAttribute('src'), window.location.href);
    scriptUrl.pathname = scriptUrl.pathname.replace(/ai-qa\.js$/, 'ai-qa.html');
    scriptUrl.search = '';
    scriptUrl.hash = '';
    return scriptUrl.href;
  } catch (error) {
    console.warn('推导 AI 助手模板地址失败:', error);
    return '';
  }
}

async function ensureLatestAssistantWidgetTemplate(config = {}) {
  const currentWidget = document.getElementById('ai-qa-widget');
  if (!currentWidget) {
    return null;
  }

  const widgetTemplateUrl = deriveAssistantWidgetTemplateUrl(config);
  if (!widgetTemplateUrl) {
    return currentWidget;
  }

  try {
    const response = await fetch(widgetTemplateUrl, {
      method: 'GET',
      cache: 'no-cache',
      headers: {
        Accept: 'text/html',
      },
    });

    if (!response.ok) {
      throw new Error(`模板请求失败: ${response.status}`);
    }

    const html = (await response.text()).trim();
    if (!html) {
      return currentWidget;
    }

    const wrapper = document.createElement('div');
    wrapper.innerHTML = html;
    const nextWidget = wrapper.firstElementChild;
    if (!nextWidget || nextWidget.id !== 'ai-qa-widget') {
      return currentWidget;
    }

    currentWidget.replaceWith(nextWidget);
    return nextWidget;
  } catch (error) {
    console.warn('加载最新 AI 助手模板失败，继续使用页面内嵌模板:', error);
    return currentWidget;
  }
}

class AIDocumentAssistant {
  constructor(config) {
    this.apiEndpoint = config.apiEndpoint || 'http://127.0.0.1:8001/api/v1/ask';
    this.streamEndpoint = config.streamEndpoint || this.deriveStreamEndpoint(this.apiEndpoint);
    this.versionsEndpoint = config.versionsEndpoint || this.deriveVersionsEndpoint(this.apiEndpoint);
    this.rateEndpoint = config.rateEndpoint || this.apiEndpoint.replace('/ask', '/rate');
    this.maxPersistedMessages = config.maxPersistedMessages || 30;
    this.maxRenderedSources = config.maxRenderedSources || 4;
    this.pageVersion = this.detectPageVersion();
    this.assistantVersions = this.buildFallbackVersions(config.version);
    this.activeVersionStorageKey = `arcs-ai-assistant-active-version:${window.location.origin}`;
    this.assistantVersion = this.resolveInitialAssistantVersion(config.version);
    this.sessionStorageKey = '';
    this.historyStorageKey = '';
    this.sessionId = '';
    this.messages = [];
    this.isLoading = false;
    this.defaultWelcomeMarkup = '';
    this.markdownRenderer = this.createMarkdownRenderer();
    this.collapseMediaQuery = window.matchMedia('(max-width: 1279px)');
    this.isCollapsedMode = false;
    this.isCollapsedOpen = false;
    this.streamPendingBuffers = new Map();
    this.streamFlushHandles = new Map();

    this.setVersionScopedState(this.assistantVersion);
    this.initUI();
    this.bindEvents();
    this.loadRuntimeVersions();
  }

  createMarkdownRenderer() {
    if (typeof window.markdownit !== 'function') {
      return null;
    }

    return window.markdownit({
      html: false,
      linkify: true,
      breaks: true,
    });
  }

  detectPageVersion() {
    const url = new URL(window.location.href);
    const pathParts = url.pathname.split('/').filter(Boolean);

    let version = 'latest';
    const versionMatch = pathParts.find(part => part.startsWith('v') || part === 'latest');
    if (versionMatch) {
      version = versionMatch;
    }

    return version;
  }

  buildFallbackVersions(configVersion) {
    const candidates = [configVersion, this.pageVersion, 'latest'];

    const deduped = [];
    const seen = new Set();
    candidates.forEach(version => {
      const normalized = String(version || '').trim();
      if (!normalized || seen.has(normalized)) {
        return;
      }
      seen.add(normalized);
      deduped.push(normalized);
    });
    return deduped.length ? deduped : ['latest'];
  }

  deriveVersionsEndpoint(apiEndpoint) {
    const normalized = String(apiEndpoint || '').trim();
    if (!normalized) {
      return '';
    }
    return normalized.replace(/\/ask(?=$|[?#])/, '/versions');
  }

  deriveStreamEndpoint(apiEndpoint) {
    const normalized = String(apiEndpoint || '').trim();
    if (!normalized) {
      return '';
    }
    return normalized.replace(/\/ask(?=$|[?#])/, '/ask/stream');
  }

  resolveInitialAssistantVersion(configVersion) {
    const storedVersion = this.loadActiveAssistantVersion();
    if (storedVersion && this.assistantVersions.includes(storedVersion)) {
      return storedVersion;
    }

    const preferredVersion = String(configVersion || '').trim() || this.pageVersion || 'latest';
    if (this.assistantVersions.includes(preferredVersion)) {
      return preferredVersion;
    }

    return this.assistantVersions[0];
  }

  loadActiveAssistantVersion() {
    try {
      return window.sessionStorage.getItem(this.activeVersionStorageKey) || '';
    } catch (error) {
      console.warn('读取 AI 助手版本失败:', error);
      return '';
    }
  }

  saveActiveAssistantVersion(version) {
    try {
      window.sessionStorage.setItem(this.activeVersionStorageKey, version);
    } catch (error) {
      console.warn('保存 AI 助手版本失败:', error);
    }
  }

  extractRuntimeVersions(payload) {
    if (!payload || !Array.isArray(payload.versions)) {
      return [];
    }

    return payload.versions
      .map(version => String(version || '').trim())
      .filter(Boolean);
  }

  async loadRuntimeVersions() {
    if (!this.versionsEndpoint) {
      return;
    }

    try {
      const response = await fetch(this.versionsEndpoint, {
        method: 'GET',
        headers: {
          Accept: 'application/json',
        },
      });
      if (!response.ok) {
        throw new Error(`获取版本列表失败: ${response.status}`);
      }

      const data = await response.json();
      const runtimeVersions = this.extractRuntimeVersions(data);
      if (runtimeVersions.length) {
        this.applyRuntimeVersions(runtimeVersions);
      }
    } catch (error) {
      console.warn('读取运行时版本列表失败，继续使用前端默认列表:', error);
    }
  }

  applyRuntimeVersions(runtimeVersions) {
    const normalizedVersions = runtimeVersions
      .map(version => String(version || '').trim())
      .filter(Boolean)
      .concat(this.buildFallbackVersions(this.pageVersion))
      .filter((version, index, all) => version && all.indexOf(version) === index);
    if (!normalizedVersions.length) {
      return;
    }

    const previousVersion = this.assistantVersion;
    this.assistantVersions = normalizedVersions;

    if (this.assistantVersions.includes(previousVersion)) {
      this.renderVersionOptions();
      return;
    }

    const nextVersion = this.assistantVersions.includes(this.pageVersion)
      ? this.pageVersion
      : this.assistantVersions[0];
    this.setVersionScopedState(nextVersion);
    this.updateHeaderVersionUI();
    this.renderVersionOptions();
    this.restoreMessages();
  }

  getSessionStorageKey() {
    return `arcs-ai-assistant-session:${window.location.origin}:${this.assistantVersion}`;
  }

  getHistoryStorageKey() {
    return `arcs-ai-assistant-history:${window.location.origin}:${this.assistantVersion}`;
  }

  setVersionScopedState(version) {
    this.assistantVersion = version;
    this.saveActiveAssistantVersion(version);
    this.sessionStorageKey = this.getSessionStorageKey();
    this.historyStorageKey = this.getHistoryStorageKey();
    this.sessionId = this.loadSessionId();
    this.messages = this.loadPersistedMessages();
  }

  loadSessionId() {
    try {
      return window.sessionStorage.getItem(this.sessionStorageKey) || '';
    } catch (error) {
      console.warn('读取 AI 助手会话失败:', error);
      return '';
    }
  }

  saveSessionId(sessionId) {
    this.sessionId = sessionId || '';

    try {
      if (this.sessionId) {
        window.sessionStorage.setItem(this.sessionStorageKey, this.sessionId);
      } else {
        window.sessionStorage.removeItem(this.sessionStorageKey);
      }
    } catch (error) {
      console.warn('保存 AI 助手会话失败:', error);
    }
  }

  normalizePersistedMessage(message) {
    if (!message || typeof message !== 'object') {
      return null;
    }

    const role = typeof message.role === 'string' ? message.role : '';
    const content = typeof message.content === 'string' ? message.content : '';
    if (!role || !content) {
      return null;
    }

    return {
      id: typeof message.id === 'string' ? message.id : `${Date.now()}-${Math.random()}`,
      role,
      content,
      sources: Array.isArray(message.sources) ? message.sources.filter(source => source && typeof source === 'object') : [],
      rating: ['good', 'medium', 'poor'].includes(message.rating) ? message.rating : null,
      showRating: Boolean(message.showRating),
      isStreaming: false,
    };
  }

  loadPersistedMessages() {
    try {
      const raw = window.sessionStorage.getItem(this.historyStorageKey);
      if (!raw) {
        return [];
      }

      const parsed = JSON.parse(raw);
      if (!Array.isArray(parsed)) {
        return [];
      }

      return parsed
        .map(message => this.normalizePersistedMessage(message))
        .filter(Boolean);
    } catch (error) {
      console.warn('读取 AI 助手历史消息失败:', error);
      return [];
    }
  }

  persistMessages() {
    const compactMessages = this.messages.slice(-this.maxPersistedMessages);
    this.messages = compactMessages;

    try {
      if (compactMessages.length) {
        window.sessionStorage.setItem(this.historyStorageKey, JSON.stringify(compactMessages));
      } else {
        window.sessionStorage.removeItem(this.historyStorageKey);
      }
    } catch (error) {
      console.warn('保存 AI 助手历史消息失败:', error);
    }
  }

  renderWelcomeState(messagesEl) {
    if (!messagesEl) {
      return;
    }

    messagesEl.innerHTML = this.defaultWelcomeMarkup;
  }

  restoreMessages() {
    const messagesEl = document.getElementById('ai-qa-messages');
    if (!messagesEl) {
      return;
    }

    this.renderWelcomeState(messagesEl);
    this.messages.forEach(message => {
      this.renderMessage(message);
    });
  }

  initUI() {
    const messagesEl = document.getElementById('ai-qa-messages');
    if (messagesEl) {
      this.defaultWelcomeMarkup = messagesEl.innerHTML;
    }

    this.updateHeaderVersionUI();
    this.renderVersionOptions();
    this.restoreMessages();
    this.syncResponsiveMode();
  }

  bindEvents() {
    const sendBtn = document.getElementById('ai-qa-send');
    const input = document.getElementById('ai-qa-input');
    const versionButton = document.getElementById('ai-qa-version-button');
    const toggleButton = document.getElementById('ai-qa-toggle');
    const closeButton = document.getElementById('ai-qa-close');

    if (sendBtn) {
      sendBtn.addEventListener('click', () => this.handleSend());
    }

    if (input) {
      input.addEventListener('keydown', event => {
        if (event.key === 'Enter' && !event.shiftKey) {
          event.preventDefault();
          this.handleSend();
        }
      });

      input.addEventListener('input', () => {
        input.style.height = 'auto';
        input.style.height = `${Math.min(input.scrollHeight, 148)}px`;
      });
    }

    if (versionButton) {
      versionButton.addEventListener('click', event => {
        event.stopPropagation();
        this.toggleVersionMenu();
      });
    }

    if (toggleButton) {
      toggleButton.addEventListener('click', event => {
        event.preventDefault();
        this.toggleCollapsedPanel();
      });
    }

    if (closeButton) {
      closeButton.addEventListener('click', event => {
        event.preventDefault();
        this.closeCollapsedPanel();
      });
    }

    document.addEventListener('click', event => {
      const switcher = document.querySelector('.ai-qa-version-switcher');
      if (switcher && !switcher.contains(event.target)) {
        this.closeVersionMenu();
      }

      if (this.isCollapsedMode && this.isCollapsedOpen) {
        const widget = this.getWidget();
        if (widget && !widget.contains(event.target)) {
          this.closeCollapsedPanel();
        }
      }
    });

    document.addEventListener('keydown', event => {
      if (event.key === 'Escape' && this.isCollapsedMode && this.isCollapsedOpen) {
        this.closeVersionMenu();
        this.closeCollapsedPanel();
      }
    });

    if (typeof this.collapseMediaQuery.addEventListener === 'function') {
      this.collapseMediaQuery.addEventListener('change', () => this.syncResponsiveMode());
    } else if (typeof this.collapseMediaQuery.addListener === 'function') {
      this.collapseMediaQuery.addListener(() => this.syncResponsiveMode());
    }
  }

  getWidget() {
    return document.getElementById('ai-qa-widget');
  }

  updateCollapsedUI() {
    const widget = this.getWidget();
    const toggleButton = document.getElementById('ai-qa-toggle');
    const closeButton = document.getElementById('ai-qa-close');

    if (!widget || !toggleButton) {
      return;
    }

    widget.classList.toggle('is-collapsed-mode', this.isCollapsedMode);
    widget.classList.toggle('is-open', !this.isCollapsedMode || this.isCollapsedOpen);

    toggleButton.setAttribute('aria-expanded', String(!this.isCollapsedMode || this.isCollapsedOpen));
    toggleButton.setAttribute('aria-hidden', String(!this.isCollapsedMode));

    if (this.isCollapsedMode && this.isCollapsedOpen) {
      toggleButton.title = '关闭 AI 助手';
    } else {
      toggleButton.title = '打开 AI 助手';
    }

    if (closeButton) {
      closeButton.setAttribute('aria-hidden', String(!this.isCollapsedMode));
    }
  }

  syncResponsiveMode() {
    const shouldCollapse = this.collapseMediaQuery.matches;

    if (this.isCollapsedMode !== shouldCollapse) {
      this.isCollapsedMode = shouldCollapse;
      this.isCollapsedOpen = shouldCollapse ? false : true;
      if (shouldCollapse) {
        this.closeVersionMenu();
      }
    } else if (!shouldCollapse) {
      this.isCollapsedOpen = true;
    }

    this.updateCollapsedUI();
  }

  openCollapsedPanel() {
    if (!this.isCollapsedMode) {
      return;
    }

    this.isCollapsedOpen = true;
    this.updateCollapsedUI();

    const input = document.getElementById('ai-qa-input');
    if (input) {
      window.setTimeout(() => input.focus(), 30);
    }
  }

  closeCollapsedPanel() {
    if (!this.isCollapsedMode) {
      return;
    }

    this.isCollapsedOpen = false;
    this.closeVersionMenu();
    this.updateCollapsedUI();
  }

  toggleCollapsedPanel() {
    if (!this.isCollapsedMode) {
      return;
    }

    if (this.isCollapsedOpen) {
      this.closeCollapsedPanel();
      return;
    }

    this.openCollapsedPanel();
  }

  updateHeaderVersionUI() {
    const versionEl = document.getElementById('ai-qa-version');
    if (versionEl) {
      versionEl.textContent = `Assistant: ${this.assistantVersion}`;
    }

    const pageVersionEl = document.getElementById('ai-qa-page-version');
    if (pageVersionEl) {
      pageVersionEl.textContent = `文档版本: ${this.pageVersion}`;
    }
  }

  renderVersionOptions() {
    const optionsEl = document.getElementById('ai-qa-version-options');
    if (!optionsEl) {
      return;
    }

    optionsEl.innerHTML = '';
    this.assistantVersions.forEach(version => {
      const option = document.createElement('button');
      option.type = 'button';
      option.className = 'ai-qa-version-option';
      option.dataset.version = version;
      if (version === this.assistantVersion) {
        option.classList.add('selected');
      }

      const label = document.createElement('span');
      label.textContent = version;
      option.appendChild(label);

      const check = document.createElement('span');
      check.className = 'ai-qa-version-option-check';
      check.textContent = version === this.assistantVersion ? '当前' : '';
      option.appendChild(check);

      option.addEventListener('click', () => {
        this.switchAssistantVersion(version);
      });

      optionsEl.appendChild(option);
    });
  }

  openVersionMenu() {
    const menu = document.getElementById('ai-qa-version-menu');
    const button = document.getElementById('ai-qa-version-button');
    if (!menu || !button) {
      return;
    }

    menu.classList.remove('hidden');
    button.setAttribute('aria-expanded', 'true');
  }

  closeVersionMenu() {
    const menu = document.getElementById('ai-qa-version-menu');
    const button = document.getElementById('ai-qa-version-button');
    if (!menu || !button) {
      return;
    }

    menu.classList.add('hidden');
    button.setAttribute('aria-expanded', 'false');
  }

  toggleVersionMenu() {
    const menu = document.getElementById('ai-qa-version-menu');
    if (!menu) {
      return;
    }

    if (menu.classList.contains('hidden')) {
      this.openVersionMenu();
      return;
    }

    this.closeVersionMenu();
  }

  switchAssistantVersion(version) {
    if (!version || version === this.assistantVersion) {
      this.closeVersionMenu();
      return;
    }

    this.setVersionScopedState(version);
    this.updateHeaderVersionUI();
    this.renderVersionOptions();
    this.restoreMessages();
    this.updateStatus(`已切换到 ${version}`);
    this.closeVersionMenu();

    window.setTimeout(() => {
      if (document.getElementById('ai-qa-status')?.textContent === `已切换到 ${version}` && !this.isLoading) {
        this.updateStatus('');
      }
    }, 1600);
  }

  async handleSend() {
    const input = document.getElementById('ai-qa-input');
    if (!input) {
      return;
    }

    const message = input.value.trim();
    if (!message || this.isLoading) {
      return;
    }

    input.value = '';
    input.style.height = 'auto';
    this.addMessage('user', message);

    this.isLoading = true;
    this.updateStatus(`正在使用 ${this.assistantVersion} 检索...`);
    this.setSendButtonState(false);

    let assistantMessageId = '';

    try {
      if (this.canUseStreamTransport()) {
        assistantMessageId = this.addMessage('assistant', '', {
          sources: [],
          rating: null,
          showRating: false,
          isStreaming: true,
        });
        const streamed = await this.sendMessageStreaming(message, assistantMessageId);
        if (!streamed) {
          this.removeMessage(assistantMessageId);
          assistantMessageId = '';
          await this.sendMessage(message);
        }
      } else {
        await this.sendMessage(message);
      }
    } catch (error) {
      console.error('发送消息失败:', error);
      if (assistantMessageId) {
        const partialMessage = this.messages.find(messageItem => messageItem.id === assistantMessageId);
        this.clearStreamState(assistantMessageId);
        if (partialMessage && partialMessage.content.trim()) {
          this.updateMessage(assistantMessageId, {
            isStreaming: false,
            showRating: false,
          });
        } else {
          this.removeMessage(assistantMessageId);
        }
      }
      this.addMessage('error', error.message || '抱歉，发生了错误。请稍后重试。');
    } finally {
      this.isLoading = false;
      this.updateStatus('');
      this.setSendButtonState(true);
    }
  }

  async sendMessage(message) {
    const controller = typeof AbortController !== 'undefined' ? new AbortController() : null;
    const timeoutId = controller
      ? window.setTimeout(() => controller.abort(), ASK_REQUEST_TIMEOUT_MS)
      : 0;
    let response;
    try {
      response = await fetch(this.apiEndpoint, {
        method: 'POST',
        headers: {
          'Content-Type': 'application/json',
        },
        signal: controller ? controller.signal : undefined,
        body: JSON.stringify({
          question: message,
          session_id: this.sessionId || undefined,
          assistant_version: this.assistantVersion,
          top_k: 4,
        }),
      });
    } catch (fetchError) {
      console.error('Fetch error:', fetchError);
      throw new Error(UNIFIED_ERROR_MESSAGE);
    } finally {
      if (timeoutId) {
        window.clearTimeout(timeoutId);
      }
    }

    if (!response.ok) {
      let errorText = '';
      try {
        errorText = await response.text();
      } catch (readError) {
        console.error('读取错误响应失败:', readError);
      }
      console.error('文档助手请求失败:', response.status, errorText);
      throw new Error(UNIFIED_ERROR_MESSAGE);
    }

    let data;
    try {
      data = await response.json();
    } catch (parseError) {
      console.error('解析问答响应失败:', parseError);
      throw new Error(UNIFIED_ERROR_MESSAGE);
    }
    if (!data || typeof data.answer !== 'string' || !data.answer.trim()) {
      console.error('问答响应缺少有效 answer:', data);
      throw new Error(UNIFIED_ERROR_MESSAGE);
    }
    if (data && data.meta && data.meta.session_id) {
      this.saveSessionId(data.meta.session_id);
    }
    this.addMessage('assistant', data.answer, {
      sources: data.sources || [],
      rating: null,
      showRating: true,
      isStreaming: false,
    });
  }

  canUseStreamTransport() {
    return Boolean(
      this.streamEndpoint
      && typeof window.fetch === 'function'
      && typeof window.TextDecoder === 'function'
    );
  }

  async sendMessageStreaming(message, assistantMessageId) {
    if (!this.canUseStreamTransport()) {
      return false;
    }

    const controller = typeof AbortController !== 'undefined' ? new AbortController() : null;
    const timeoutId = controller
      ? window.setTimeout(() => controller.abort(), ASK_REQUEST_TIMEOUT_MS)
      : 0;
    let response;

    try {
      response = await fetch(this.streamEndpoint, {
        method: 'POST',
        headers: {
          Accept: 'text/event-stream',
          'Content-Type': 'application/json',
        },
        signal: controller ? controller.signal : undefined,
        body: JSON.stringify({
          question: message,
          session_id: this.sessionId || undefined,
          assistant_version: this.assistantVersion,
          top_k: 4,
        }),
      });
    } catch (error) {
      console.warn('流式请求失败，回退到普通请求:', error);
      if (timeoutId) {
        window.clearTimeout(timeoutId);
      }
      return false;
    }

    const contentType = String(response.headers.get('content-type') || '').toLowerCase();
    if (!response.ok || !response.body || !contentType.includes('text/event-stream')) {
      if (timeoutId) {
        window.clearTimeout(timeoutId);
      }
      return false;
    }

    const reader = response.body.getReader();
    const decoder = new TextDecoder('utf-8');
    let buffer = '';
    let receivedEvents = false;
    let sawDone = false;

    try {
      while (true) {
        const { value, done } = await reader.read();
        buffer += decoder.decode(value || new Uint8Array(), { stream: !done });

        const parsed = this.extractStreamEvents(buffer, done);
        buffer = parsed.buffer;

        parsed.events.forEach(event => {
          receivedEvents = true;
          const outcome = this.applyStreamEvent(event, assistantMessageId);
          if (outcome?.type === 'done') {
            sawDone = true;
          } else if (outcome?.type === 'error') {
            throw new Error(outcome.message || UNIFIED_ERROR_MESSAGE);
          }
        });

        if (done) {
          break;
        }
      }
    } catch (error) {
      if (!receivedEvents) {
        return false;
      }
      if (error && error.name === 'AbortError') {
        throw new Error(UNIFIED_ERROR_MESSAGE);
      }
      throw error;
    } finally {
      if (timeoutId) {
        window.clearTimeout(timeoutId);
      }
    }

    if (!receivedEvents) {
      return false;
    }
    if (!sawDone) {
      throw new Error(UNIFIED_ERROR_MESSAGE);
    }
    return true;
  }

  extractStreamEvents(buffer, flush = false) {
    const normalized = String(buffer || '').replace(/\r\n/g, '\n');
    const parts = normalized.split('\n\n');
    const pending = flush ? '' : (parts.pop() || '');
    const events = parts
      .map(rawEvent => this.parseStreamEvent(rawEvent))
      .filter(Boolean);
    return { events, buffer: pending };
  }

  parseStreamEvent(rawEvent) {
    const text = String(rawEvent || '').trim();
    if (!text) {
      return null;
    }

    let eventName = 'message';
    const dataLines = [];
    text.split('\n').forEach(line => {
      if (line.startsWith('event:')) {
        eventName = line.slice(6).trim();
      } else if (line.startsWith('data:')) {
        dataLines.push(line.slice(5).trimStart());
      }
    });

    let data = null;
    const payload = dataLines.join('\n');
    if (payload) {
      try {
        data = JSON.parse(payload);
      } catch (error) {
        console.warn('解析流式事件失败:', error, payload);
        return null;
      }
    }

    return { event: eventName, data };
  }

  applyStreamEvent(streamEvent, assistantMessageId) {
    if (!streamEvent || !assistantMessageId) {
      return null;
    }

    const { event, data } = streamEvent;
    if (event === 'status') {
      this.updateStatus(data && data.message ? data.message : '');
      return null;
    }

    if (event === 'answer_delta') {
      const delta = data && typeof data.delta === 'string' ? data.delta : '';
      if (delta) {
        this.queueStreamDelta(assistantMessageId, delta);
      }
      return null;
    }

    if (event === 'answer_reset') {
      this.clearStreamState(assistantMessageId);
      this.updateMessage(assistantMessageId, {
        content: '',
        sources: [],
        rating: null,
        showRating: false,
        isStreaming: true,
      });
      return null;
    }

    if (event === 'done') {
      this.flushStreamBuffer(assistantMessageId);
      const answer = data && typeof data.answer === 'string' ? data.answer : '';
      if (!answer.trim()) {
        return { type: 'error', message: UNIFIED_ERROR_MESSAGE };
      }
      if (data && data.meta && data.meta.session_id) {
        this.saveSessionId(data.meta.session_id);
      }
      this.updateMessage(assistantMessageId, {
        content: answer,
        sources: Array.isArray(data && data.sources) ? data.sources : [],
        rating: null,
        showRating: true,
        isStreaming: false,
      });
      return { type: 'done' };
    }

    if (event === 'error') {
      this.flushStreamBuffer(assistantMessageId);
      this.updateMessage(assistantMessageId, {
        isStreaming: false,
        showRating: false,
      });
      return {
        type: 'error',
        message: (data && data.message && data.message !== 'request_failed')
          ? data.message
          : UNIFIED_ERROR_MESSAGE,
      };
    }

    return null;
  }

  addMessage(role, content, options = {}) {
    const message = {
      id: options.id || `${Date.now()}-${Math.random()}`,
      role,
      content,
      sources: Array.isArray(options.sources) ? options.sources : [],
      rating: options.rating || null,
      showRating: Boolean(options.showRating),
      isStreaming: Boolean(options.isStreaming),
    };

    if (role === 'assistant') {
      this.messages = this.messages.map(existingMessage => {
        if (existingMessage.role !== 'assistant') {
          return existingMessage;
        }
        return { ...existingMessage, showRating: false };
      });
      this.clearRenderedRatings();
      message.showRating = Boolean(options.showRating);
    }

    this.messages.push(message);
    this.persistMessages();
    return this.renderMessage(message);
  }

  findMessageIndex(messageId) {
    return this.messages.findIndex(message => message.id === messageId);
  }

  updateMessage(messageId, updates = {}) {
    const index = this.findMessageIndex(messageId);
    if (index === -1) {
      return null;
    }

    const nextMessage = {
      ...this.messages[index],
      ...updates,
    };
    this.messages[index] = nextMessage;
    this.persistMessages();
    return this.renderMessage(nextMessage);
  }

  removeMessage(messageId) {
    const index = this.findMessageIndex(messageId);
    if (index === -1) {
      return;
    }

    this.clearStreamState(messageId);
    this.messages.splice(index, 1);
    this.persistMessages();

    const element = document.getElementById(`message-${messageId}`);
    if (element) {
      element.remove();
    }

    if (!this.messages.length) {
      const messagesEl = document.getElementById('ai-qa-messages');
      this.renderWelcomeState(messagesEl);
    }
  }

  clearStreamState(messageId) {
    this.streamPendingBuffers.delete(messageId);
    const handle = this.streamFlushHandles.get(messageId);
    if (!handle) {
      return;
    }

    this.streamFlushHandles.delete(messageId);
    if (handle.type === 'raf' && typeof window.cancelAnimationFrame === 'function') {
      window.cancelAnimationFrame(handle.id);
      return;
    }
    window.clearTimeout(handle.id);
  }

  queueStreamDelta(messageId, delta) {
    const previous = this.streamPendingBuffers.get(messageId) || '';
    this.streamPendingBuffers.set(messageId, previous + delta);

    if (this.streamFlushHandles.has(messageId)) {
      return;
    }

    const flush = () => {
      this.streamFlushHandles.delete(messageId);
      this.flushStreamBuffer(messageId);
    };

    if (typeof window.requestAnimationFrame === 'function') {
      const id = window.requestAnimationFrame(flush);
      this.streamFlushHandles.set(messageId, { type: 'raf', id });
      return;
    }

    const id = window.setTimeout(flush, 24);
    this.streamFlushHandles.set(messageId, { type: 'timeout', id });
  }

  flushStreamBuffer(messageId) {
    const pending = this.streamPendingBuffers.get(messageId);
    if (!pending) {
      return;
    }

    this.streamPendingBuffers.delete(messageId);
    const index = this.findMessageIndex(messageId);
    if (index === -1) {
      return;
    }

    const message = this.messages[index];
    this.updateMessage(messageId, {
      content: `${message.content || ''}${pending}`,
      isStreaming: true,
    });
  }

  clearRenderedRatings() {
    const messagesEl = document.getElementById('ai-qa-messages');
    if (!messagesEl) {
      return;
    }

    const oldRatings = messagesEl.querySelectorAll('.ai-qa-rating');
    oldRatings.forEach(el => el.remove());
  }

  buildAssistantMessageStack(message) {
    const stackDiv = document.createElement('div');
    stackDiv.className = 'ai-qa-assistant-stack';

    const contentDiv = document.createElement('div');
    contentDiv.className = 'ai-qa-message-content';
    if (message.isStreaming) {
      contentDiv.classList.add('is-streaming');
    }
    if (message.content.trim()) {
      contentDiv.innerHTML = this.formatMarkdown(message.content);
    } else {
      contentDiv.innerHTML = '<p class="ai-qa-stream-placeholder">正在整理回答...</p>';
    }
    stackDiv.appendChild(contentDiv);

    const displaySources = this.pickDisplaySources(message.sources || []);
    if (displaySources.length) {
      const sourcesSection = document.createElement('div');
      sourcesSection.className = 'ai-qa-meta-section ai-qa-sources-section';

      const sourcesTitle = document.createElement('div');
      sourcesTitle.className = 'ai-qa-meta-title';
      sourcesTitle.textContent = '相关链接';
      sourcesSection.appendChild(sourcesTitle);

      const sourcesDiv = document.createElement('div');
      sourcesDiv.className = 'ai-qa-sources';
      sourcesSection.appendChild(sourcesDiv);
      this.renderSources(displaySources, sourcesDiv);
      stackDiv.appendChild(sourcesSection);
    }

    if (message.showRating) {
      const ratingDiv = this.createRatingButtons(message.id, message.rating);
      stackDiv.appendChild(ratingDiv);
    }

    return stackDiv;
  }

  buildPlainMessageContent(message) {
    const contentDiv = document.createElement('div');
    contentDiv.className = 'ai-qa-message-content';
    contentDiv.textContent = message.content;
    return contentDiv;
  }

  patchExistingMessage(messageDiv, message) {
    messageDiv.className = `ai-qa-message ai-qa-message-${message.role}`;

    if (message.role === 'assistant') {
      const nextStack = this.buildAssistantMessageStack(message);
      const existingStack = messageDiv.querySelector('.ai-qa-assistant-stack');
      if (existingStack) {
        existingStack.replaceWith(nextStack);
      } else {
        messageDiv.appendChild(nextStack);
      }
      return;
    }

    const nextContent = this.buildPlainMessageContent(message);
    const existingContent = messageDiv.querySelector('.ai-qa-message-content');
    if (existingContent) {
      existingContent.replaceWith(nextContent);
    } else {
      messageDiv.appendChild(nextContent);
    }
  }

  renderMessage(message) {
    const messagesEl = document.getElementById('ai-qa-messages');
    if (!messagesEl) {
      return null;
    }

    const welcomeEl = messagesEl.querySelector('.ai-qa-welcome');
    if (welcomeEl) {
      welcomeEl.remove();
    }

    const messageId = `message-${message.id}`;
    const existingMessageDiv = document.getElementById(messageId);

    if (existingMessageDiv) {
      this.patchExistingMessage(existingMessageDiv, message);
      this.scrollToBottom();
      return message.id;
    }

    const messageDiv = document.createElement('div');
    messageDiv.id = messageId;
    messageDiv.className = `ai-qa-message ai-qa-message-${message.role}`;

    if (message.role === 'assistant') {
      messageDiv.appendChild(this.buildAssistantMessageStack(message));
    } else {
      messageDiv.appendChild(this.buildPlainMessageContent(message));
    }

    messagesEl.appendChild(messageDiv);
    this.scrollToBottom();
    return message.id;
  }

  renderSources(sources, sourcesEl) {
    if (!sourcesEl || !Array.isArray(sources)) {
      return;
    }

    sourcesEl.innerHTML = '';
    sources.forEach(source => {
      if (!source.displayUrl) {
        return;
      }

      const sourceLink = document.createElement('a');
      sourceLink.href = source.displayUrl;
      sourceLink.target = '_self';
      sourceLink.className = 'ai-qa-source-link';
      sourceLink.textContent = source.displayLabel;
      sourceLink.title = source.title || source.displayUrl;
      sourcesEl.appendChild(sourceLink);
    });
  }

  normalizeSourceUrl(url) {
    try {
      return new URL(url, window.location.href);
    } catch (error) {
      return null;
    }
  }

  deriveSourceLabel(source) {
    const normalizedUrl = this.normalizeSourceUrl(source.url);
    const genericNames = new Set(['readme', 'index']);

    if (normalizedUrl) {
      const segments = normalizedUrl.pathname.split('/').filter(Boolean);
      if (segments.length) {
        const lastSegment = segments[segments.length - 1];
        const stem = lastSegment.replace(/\.html?$/i, '');
        const normalizedStem = stem.toLowerCase();
        if (stem && !genericNames.has(normalizedStem)) {
          return decodeURIComponent(stem);
        }

        if (segments.length >= 2) {
          return decodeURIComponent(segments[segments.length - 2]);
        }
      }
    }

    return String(source.title || source.url || '').trim();
  }

  pickDisplaySources(sources) {
    const uniqueSources = [];
    const seenPageKeys = new Set();

    sources.forEach(source => {
      if (!source || !source.url) {
        return;
      }

      const normalizedUrl = this.normalizeSourceUrl(source.url);
      if (!normalizedUrl) {
        return;
      }

      const pageKey = `${normalizedUrl.origin}${normalizedUrl.pathname}`;
      if (seenPageKeys.has(pageKey)) {
        return;
      }
      seenPageKeys.add(pageKey);

      uniqueSources.push({
        ...source,
        displayUrl: normalizedUrl.href,
        displayLabel: this.deriveSourceLabel(source),
      });
    });

    return uniqueSources.slice(0, this.maxRenderedSources);
  }

  formatMarkdown(text) {
    const content = String(text || '');
    if (this.markdownRenderer) {
      return this.markdownRenderer.render(content);
    }

    return content
      .replace(/&/g, '&amp;')
      .replace(/</g, '&lt;')
      .replace(/>/g, '&gt;')
      .replace(/\n/g, '<br>');
  }

  createRatingButtons(messageId, selectedRating = null) {
    const ratingDiv = document.createElement('div');
    ratingDiv.className = 'ai-qa-rating';
    ratingDiv.dataset.messageId = messageId;

    const label = document.createElement('span');
    label.className = 'ai-qa-rating-label';
    label.textContent = '回答有帮助吗？';
    ratingDiv.appendChild(label);

    const btnGroup = document.createElement('div');
    btnGroup.className = 'ai-qa-rating-group';

    const ratings = [
      { value: 'good', text: '优' },
      { value: 'medium', text: '中' },
      { value: 'poor', text: '差' },
    ];

    ratings.forEach(({ value, text }) => {
      const btn = document.createElement('button');
      btn.type = 'button';
      btn.className = `ai-qa-rating-btn ai-qa-rating-${value}`;
      btn.textContent = text;
      btn.dataset.rating = value;
      if (selectedRating === value) {
        btn.classList.add('selected');
      }
      btn.addEventListener('click', event => {
        event.preventDefault();
        event.stopPropagation();
        this.submitRating(value, ratingDiv);
      });
      btnGroup.appendChild(btn);
    });

    if (selectedRating) {
      const buttons = btnGroup.querySelectorAll('.ai-qa-rating-btn');
      buttons.forEach(btn => { btn.disabled = true; });
      label.textContent = '感谢反馈！';
    }

    ratingDiv.appendChild(btnGroup);
    return ratingDiv;
  }

  updateMessageRating(messageId, rating) {
    this.messages = this.messages.map(message => {
      if (message.id !== messageId) {
        return message;
      }
      return { ...message, rating };
    });
    this.persistMessages();
  }

  async submitRating(rating, ratingDiv) {
    const buttons = ratingDiv.querySelectorAll('.ai-qa-rating-btn');
    const label = ratingDiv.querySelector('.ai-qa-rating-label');

    if (!this.sessionId) {
      if (label) {
        label.textContent = '当前会话未就绪，请先重新提问后再评分';
      }
      return;
    }

    buttons.forEach(btn => { btn.disabled = true; });

    try {
      const response = await fetch(this.rateEndpoint, {
        method: 'POST',
        headers: { 'Content-Type': 'application/json' },
        body: JSON.stringify({
          session_id: this.sessionId,
          rating,
        }),
      });

      if (!response.ok) {
        throw new Error(`评分请求失败: ${response.status}`);
      }

      buttons.forEach(btn => {
        if (btn.dataset.rating === rating) {
          btn.classList.add('selected');
        }
      });

      this.updateMessageRating(ratingDiv.dataset.messageId, rating);

      if (label) {
        label.textContent = '感谢反馈！';
      }
    } catch (error) {
      console.error('提交评分失败:', error);
      buttons.forEach(btn => { btn.disabled = false; });
      if (label) {
        label.textContent = '评分失败，请重试';
      }
    }
  }

  scrollToBottom() {
    const messagesEl = document.getElementById('ai-qa-messages');
    if (messagesEl) {
      messagesEl.scrollTop = messagesEl.scrollHeight;
    }
  }

  updateStatus(status) {
    const statusEl = document.getElementById('ai-qa-status');
    if (statusEl) {
      statusEl.textContent = status;
    }
  }

  setSendButtonState(enabled) {
    const sendBtn = document.getElementById('ai-qa-send');
    if (sendBtn) {
      sendBtn.disabled = !enabled;
      sendBtn.classList.toggle('disabled', !enabled);
    }
  }
}

document.addEventListener('DOMContentLoaded', () => {
  const bootstrap = async () => {
    const config = window.AI_ASSISTANT_CONFIG || {
      apiEndpoint: 'http://127.0.0.1:8001/api/v1/ask',
    };

    if (!shouldEnableAssistant(config)) {
      toggleAssistantVisibility(false);
      return;
    }

    const widget = await ensureLatestAssistantWidgetTemplate(config);
    if (!widget) {
      return;
    }

    toggleAssistantVisibility(true);
    window.aiAssistant = new AIDocumentAssistant(config);
  };

  bootstrap().catch(error => {
    console.error('初始化 AI 助手失败:', error);
  });
});
