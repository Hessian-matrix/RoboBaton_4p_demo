'use strict';

class RecordingView {
  constructor() {
    this.status = null; this.receivedAt = 0; this.busy = false; this.querying = false; this.closed = false;
    this.uncertainAck = null; this.notice = ''; this.noticeParams = {}; this.request = null; this.queryFailed = false; this.mutationEpoch = 0;
    this.tf = null; this.pendingEject = null; this.tfNotice = ''; this.ejectConfirmation = null;
    this.node = id => document.getElementById(`recording-${id}`);
    this.node('form').addEventListener('submit', event => { event.preventDefault(); this.mutate('start'); });
    this.node('stop').addEventListener('click', () => this.mutate('stop'));
    this.node('refresh').addEventListener('click', () => this.poll());
    this.node('tf-refresh').addEventListener('click', () => this.poll());
    this.node('eject').addEventListener('click', () => this.confirmEject());
    this.node('eject-confirm').addEventListener('click', () => this.mutate('eject'));
    this.node('eject-cancel').addEventListener('click', () => { this.ejectConfirmation = null; this.render(); this.node('eject').focus(); });
    this.node('format').addEventListener('change', () => this.optionsChanged());
    this.node('skip').addEventListener('change', () => this.optionsChanged());
    this.node('storage').addEventListener('change', () => this.render());
    this.optionsChanged();
    this.watchdog = setInterval(() => this.render(), 250);
  }
  optionsChanged() {
    const mp4 = this.node('format').value === 'mp4';
    if (mp4) this.node('skip').value = '0';
    if (this.node('skip').value === '1') this.node('interval').value = '2';
    this.render();
  }
  fresh() { return this.status !== null && performance.now() - this.receivedAt >= 0 && performance.now() - this.receivedAt <= 1000; }
  decimal(value) { return typeof value === 'string' && /^(0|[1-9][0-9]{0,19})$/.test(value) && BigInt(value) <= 18446744073709551615n; }
  readTf(tf) {
    if (!tf || !['ready', 'absent', 'checking', 'read_only', 'error', 'unavailable', 'ejecting', 'ejected', 'busy'].includes(tf.state) ||
        !['exfat', 'vfat', 'ext4', ''].includes(tf.filesystem) ||
        !['total_bytes', 'used_bytes', 'free_bytes', 'diskseq'].every(key => this.decimal(tf[key]))) return null;
    const total = BigInt(tf.total_bytes); const used = BigInt(tf.used_bytes); const free = BigInt(tf.free_bytes);
    if ((['ejected', 'ejecting'].includes(tf.state) && tf.diskseq === '0') ||
        used + free > total || (total > 0n && (!tf.filesystem || tf.diskseq === '0')) ||
        (['ready', 'busy'].includes(tf.state) && total === 0n)) return null;
    return tf;
  }
  mountedTf() { return this.tf !== null && ['ready', 'busy'].includes(this.tf.state); }
  reconcileEject() {
    const pending = this.pendingEject; const tf = this.tf;
    if (!pending || !this.fresh() || !tf) return;
    let notice = '';
    if (tf.diskseq !== '0' && tf.diskseq !== pending.diskseq) notice = 'TF 卡已变化；原卡卸载结果未确认，请重新检查。';
    else if (tf.state === 'ejected' && tf.diskseq === pending.diskseq) notice = '设备已完成卸载，TF 卡可安全拔出。';
    else if (tf.state === 'busy') notice = '卸载被拒绝：TF 卡仍在使用，尚不可拔出；录制仍可使用此卡。';
    else if (pending.acknowledged && tf.state === 'ready' && this.status.can_start) notice = '设备未完成弹出，TF 卡仍挂载；请检查设备状态，不要拔卡。';
    else if (tf.state === 'absent') notice = 'TF 卡已不在设备中；未确认安全卸载完成。';
    else if (['error', 'read_only'].includes(tf.state)) notice = 'TF 卡卸载未完成；请检查设备状态，不要拔卡。';
    if (notice) { this.pendingEject = null; this.tfNotice = notice; }
  }
  accept(status, age = 0) {
    const decimal = value => this.decimal(value);
    if (!status || !['idle', 'starting', 'recording', 'stopping', 'complete', 'partial', 'failed'].includes(status.state) ||
        !['request_id', 'session_id', 'elapsed_ms', 'bytes_written', 'dropped_groups', 'free_bytes'].every(key => decimal(status[key])) ||
        typeof status.can_start !== 'boolean' || typeof status.mp4_available !== 'boolean' ||
        (status.dropped_frames !== undefined && !decimal(status.dropped_frames)) ||
        typeof status.data_complete !== 'boolean' || typeof status.cleanup_complete !== 'boolean' ||
        !Number.isFinite(age) || age < 0) {
      this.receivedAt = -Infinity; this.render(); throw new Error('无效录制状态');
    }
    const previousTf = this.tf;
    this.status = status; this.receivedAt = performance.now() - age; this.tf = this.readTf(status.tf);
    if (!this.pendingEject && (!this.tf || (previousTf &&
        (previousTf.diskseq !== this.tf.diskseq || previousTf.state !== this.tf.state)))) this.tfNotice = '';
    this.reconcileEject();
    if (this.queryFailed) { this.notice = ''; this.noticeParams = {}; this.queryFailed = false; }
    if (this.fresh() && this.uncertainAck !== null && status.request_id !== this.uncertainAck) {
      this.uncertainAck = null; this.notice = '已查询到新的设备确认，请依据下方真实状态操作。'; this.noticeParams = {};
    }
    this.render();
  }
  render() {
    const status = this.status; const fresh = this.fresh();
    if (!fresh || !this.tf) this.tfNotice = '';
    const locked = !fresh || this.busy || this.uncertainAck !== null || this.pendingEject !== null;
    const active = status && ['starting', 'recording', 'stopping'].includes(status.state);
    const startupMp4 = status?.format === 'mp4' && status.health_scope === 'producer_session';
    const configure = !locked && status.can_start && !active;
    this.node('format').disabled = !configure;
    this.node('storage').disabled = !configure;
    this.node('mp4-option').disabled = !fresh || !status.mp4_available;
    const mp4 = this.node('format').value === 'mp4';
    this.node('skip').disabled = !configure || mp4;
    this.node('interval').disabled = !configure || this.node('skip').value === '1';
    const selectedTf = this.node('storage').value === 'tf';
    const tfStart = this.mountedTf() && BigInt(this.tf.free_bytes) >= 67108864n;
    this.node('start').disabled = !configure || (mp4 && !status.mp4_available) || (selectedTf && !tfStart);
    this.node('eject').disabled = this.closed || !configure || !this.mountedTf();
    if (this.ejectConfirmation && (this.node('eject').disabled ||
        this.ejectConfirmation.diskseq !== this.tf.diskseq || this.ejectConfirmation.session !== status.session_id)) this.ejectConfirmation = null;
    this.node('eject-confirmation').hidden = this.ejectConfirmation === null;
    this.node('eject-confirm').disabled = this.node('eject').disabled || this.ejectConfirmation === null;
    this.node('refresh').disabled = this.busy || this.querying;
    this.node('tf-refresh').disabled = this.busy || this.querying;
    i18n.text(this.node('selected-storage'), selectedTf ? '已选启动位置：TF 卡' : '已选启动位置：运行目录 / eMMC');
    this.renderTf(fresh, active, selectedTf);
    this.node('stop').disabled = locked || !status || status.state !== 'recording' || startupMp4;
    this.node('form').setAttribute('aria-busy', String(this.busy));
    const labels = { idle: '空闲', starting: '正在启动', recording: '录制中', stopping: '正在停止 · 排空 / 封装中', complete: '录制完成', partial: '部分完成', failed: '录制失败' };
    i18n.text(this.node('state'), fresh ? labels[status.state] : '状态不可用 / 已过期 · 控制已禁用');
    this.node('state').classList.toggle('stale', !fresh);
    const shortcut = this.node('shortcut');
    const phase = fresh && active ? status.state : '';
    const shortcutLabel = phase === 'stopping' ? '收尾中' : phase ? labels[phase] : '录制';
    if (shortcut.textContent !== i18n.t(shortcutLabel)) i18n.text(shortcut, shortcutLabel);
    shortcut.classList.toggle('active', Boolean(phase));
    let message = this.notice; let params = this.noticeParams;
    if (this.uncertainAck !== null) { message = '命令结果不确定，正在查询设备确认。请勿盲目重试；录制可能仍在运行。'; params = {}; }
    else if (this.busy) { message = '等待设备确认命令；收到确认后继续查询实际录制状态。'; params = {}; }
    else if (fresh && status.state === 'stopping') { message = '设备正在排空写入队列、关闭文件或完成 MP4 封装。请等待最终结果，不要断电。'; params = {}; }
    else if (fresh && startupMp4 && status.state === 'recording') { message = '启动时自动录制的 MP4 需要正常退出应用才能完成；不能从网页停止。'; params = {}; }
    else if (!fresh && !message) { message = '等待设备实时录制状态；不会使用过期数据执行控制。'; params = {}; }
    i18n.text(this.node('message'), message, params);
    if (!status) return;
    const put = (id, source, params = {}) => { i18n.text(this.node(id), source, params); };
    const milliseconds = BigInt(status.elapsed_ms); const seconds = milliseconds / 1000n;
    put('duration', `${seconds / 3600n}:${String(seconds / 60n % 60n).padStart(2, '0')}:${String(seconds % 60n).padStart(2, '0')}`);
    const bytes = BigInt(status.bytes_written); const gigabytes = bytes >= 1000000000n;
    const unit = gigabytes ? 1000000000n : 1000000n;
    const hundredths = (bytes * 100n + unit / 2n) / unit;
    put('bytes', `${hundredths / 100n}.${String(hundredths % 100n).padStart(2, '0')} ${gigabytes ? 'GB' : 'MB'}`);
    put('free', `${status.free_bytes} B`);
    const frameDrops = status.format === 'mp4' && status.dropped_frames !== undefined;
    put('drops', frameDrops ? status.dropped_frames : status.dropped_groups);
    put('drop-label', frameDrops ? '已丢弃编码帧数' : '已丢弃组数');
    put('session', status.session_id);
    const destination = status.storage === 'tf' ? '{format} / TF 卡' : status.storage === 'runtime' ? '{format} / 运行目录 / eMMC' : '—';
    put('destination', active ? '当前会话：{destination}' : '上次会话：{destination}', {destination: {source: destination, params: {format: status.format || '—'}}});
    put('path', status.path || '设备尚未分配路径');
    put('error', status.error === 'Low storage: recording stopped to reserve finalization space' ?
      '存储空间不足：设备已自动停止录制，为文件收尾预留空间。请等待最终结果。' : status.error || '');
    this.node('error').hidden = !status.error;
    put('outcome', status.outcome || (active ? '尚未产生最终结果' : '—'));
    put('completion', '数据完整：{data} · 清理完成：{cleanup}', {data: status.data_complete ? '是' : '否', cleanup: status.cleanup_complete ? '是' : '否'});
    put('scope', status.health_scope || '录制会话');
    put('mp4-help', fresh && !status.mp4_available ? '当前设备不支持 MP4：需要四路相机及 H.264 编码。可选择 ROS bag。' : 'MP4 使用四路 H.264 视频；不支持隔帧保存。');
  }
  renderTf(fresh, active, selectedTf) {
    const tf = fresh ? this.tf : null;
    const labels = { ready: '可用', absent: '未插卡', checking: '正在检查', read_only: '只读', error: '存储错误',
      unavailable: '存储服务不可用', ejecting: '正在卸载 · 请勿拔卡', ejected: '已安全卸载', busy: '卸载被拒绝 · 仍在使用' };
    i18n.text(this.node('tf-state'), !fresh ? 'TF 状态不可用 / 已过期' : tf ? labels[tf.state] : 'TF 状态缺失或无效');
    const capacity = tf && ['ready', 'busy', 'read_only'].includes(tf.state) && BigInt(tf.total_bytes) > 0n;
    const gib = value => {
      const hundredths = (BigInt(value) * 100n + 536870912n) / 1073741824n;
      return `${hundredths / 100n}.${String(hundredths % 100n).padStart(2, '0')} GiB`;
    };
    for (const field of ['total', 'used', 'free']) i18n.text(this.node(`tf-${field}`), capacity ? gib(tf[`${field}_bytes`]) : '—');
    i18n.text(this.node('tf-filesystem'), tf?.filesystem || '—');
    this.node('tf-meter').hidden = !capacity;
    if (capacity) this.node('tf-meter').value = Number(BigInt(tf.used_bytes) * 10000n / BigInt(tf.total_bytes)) / 100;
    let warning = '';
    if (active || (fresh && !this.status.can_start)) warning = '录制或收尾期间禁止卸载、拔卡或断电；请等待设备最终结果。';
    else if (selectedTf && (!tf || !this.mountedTf())) warning = '所选 TF 卡当前不可用于录制；不会自动切换位置。可手动选择运行目录 / eMMC。';
    else if (capacity && BigInt(tf.free_bytes) < 67108864n) warning = 'TF 可用空间不足 64 MiB，禁止开始 TF 录制；仍可安全卸载。';
    else if (capacity && BigInt(tf.free_bytes) < 268435456n) warning = 'TF 可用空间低于 256 MiB，建议先释放空间。';
    i18n.text(this.node('tf-warning'), warning);
    let message = fresh ? this.tfNotice : '';
    if (this.pendingEject) message = this.pendingEject.uncertain ? '卸载结果不确定，正在查询设备；不要重试或拔卡。' : '已请求卸载，等待设备实际完成；现在不要拔卡。';
    else if (!message && tf?.state === 'ejected') message = '设备已完成卸载，TF 卡可安全拔出。';
    else if (!message && tf?.state === 'busy') message = '卸载被拒绝：TF 卡仍在使用，尚不可拔出；录制仍可使用此卡。';
    i18n.text(this.node('tf-message'), message);
  }
  async poll() {
    if (this.closed || this.querying) return;
    if (this.busy) { clearTimeout(this.timer); this.timer = setTimeout(() => this.poll(), 400); return; }
    clearTimeout(this.timer); this.querying = true; this.render();
    const epoch = this.mutationEpoch;
    const sentAt = performance.now();
    try {
      const response = await fetch('/api/v1/recording', { signal: AbortSignal.timeout(1500) });
      const body = await response.json();
      if (!response.ok) throw new Error(body.error?.message || '设备录制状态不可用');
      const ageHeader = response.headers.get('X-Recording-Status-Age-Ms');
      if (ageHeader !== null && !/^(0|[1-9][0-9]*)$/.test(ageHeader)) throw new Error('无效录制状态');
      if (!this.closed && epoch === this.mutationEpoch && !this.busy) this.accept(body, Number(ageHeader || 0) + performance.now() - sentAt);
    } catch (error) {
      if (!this.closed && epoch === this.mutationEpoch && !this.busy) {
        this.receivedAt = -Infinity; this.queryFailed = true;
        this.notice = '查询失败：{error}。控制已禁用。'; this.noticeParams = {error: error.message}; this.render();
      }
    } finally {
      this.querying = false;
      if (!this.closed) { this.render(); this.timer = setTimeout(() => this.poll(), 400); }
    }
  }
  confirmEject() {
    this.render();
    if (this.node('eject').disabled) return;
    this.ejectConfirmation = { diskseq: this.tf.diskseq, session: this.status.session_id };
    this.render(); this.node('eject-confirm').focus();
  }
  async mutate(action) {
    this.render();
    if (!['start', 'stop', 'eject'].includes(action) || this.closed || this.busy || !this.fresh() ||
        this.uncertainAck !== null || this.pendingEject !== null || this.node(action).disabled) return;
    if (action === 'eject' && this.ejectConfirmation === null) return;
    const beforeAck = this.status.request_id;
    const payload = { action, expected_session_id: this.status.session_id };
    if (action === 'start') {
      if (!this.node('form').checkValidity()) {
        this.node('advanced').open = true;
        requestAnimationFrame(() => this.node('form').reportValidity());
        return;
      }
      Object.assign(payload, { format: this.node('format').value, storage: this.node('storage').value,
        frame_skip: Number(this.node('skip').value), drop_min_interval: Number(this.node('interval').value) });
      if (payload.frame_skip === 1 && payload.drop_min_interval !== 2) return;
      if (payload.storage === 'tf') payload.expected_diskseq = this.tf.diskseq;
    }
    if (action === 'eject') {
      payload.expected_diskseq = this.tf.diskseq;
      this.pendingEject = { diskseq: this.tf.diskseq, acknowledged: false, uncertain: false };
      this.ejectConfirmation = null; this.tfNotice = '';
    }
    this.busy = true; this.notice = ''; this.noticeParams = {}; this.mutationEpoch++; this.render();
    const abort = new AbortController(); this.request = abort;
    const timeout = setTimeout(() => abort.abort(), 4500);
    try {
      const response = await fetch('/api/v1/recording', { method: 'POST', headers: { 'Content-Type': 'application/json' }, body: JSON.stringify(payload), signal: abort.signal });
      const body = await response.json();
      if (!response.ok) {
        if (action === 'eject') {
          if (body.error?.code === 'recording_uncertain' || response.status >= 500) this.pendingEject.uncertain = true;
          else this.pendingEject = null;
        } else if (body.error?.code === 'recording_uncertain') this.uncertainAck = beforeAck;
        throw new Error(body.error?.message || '设备拒绝录制命令');
      }
      if (action === 'eject') this.pendingEject.acknowledged = true;
      else this.uncertainAck = beforeAck;
      if (!this.closed) {
        this.accept(body, 1001);
        this.notice = '设备已确认命令；以下状态与最终结果均来自设备，不代表文件已经保存完成。'; this.noticeParams = {};
      }
    } catch (error) {
      if (!this.closed) {
        if (action === 'eject' && this.pendingEject) this.pendingEject.uncertain = true;
        else if (error.name === 'AbortError' || error instanceof TypeError || error instanceof SyntaxError) this.uncertainAck = beforeAck;
        this.notice = '命令未确认成功：{error}。请查询实际状态，不要盲目重试。'; this.noticeParams = {error: error.message};
      }
    } finally {
      clearTimeout(timeout); this.request = null; this.busy = false;
      if (!this.closed) { this.render(); this.poll(); }
    }
  }
  close() {
    this.closed = true; clearTimeout(this.timer); clearInterval(this.watchdog);
    // Aborting an HTTP wait does not send a stop command to the device.
    this.request?.abort();
  }
}
