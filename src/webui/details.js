export function detailEntry(title, content, { label = title } = {}) {
  const entry = document.createElement('span');
  entry.className = 'ui-details';
  const button = document.createElement('button');
  button.type = 'button';
  button.className = 'ui-help-trigger';
  button.textContent = label;
  button.setAttribute('aria-label', title);
  button.setAttribute('aria-haspopup', 'dialog');
  button.setAttribute('aria-expanded', 'false');
  const dialog = document.createElement('dialog');
  dialog.className = 'ui-dialog';
  dialog.setAttribute('aria-label', title);
  const header = document.createElement('header');
  header.className = 'ui-dialog-header';
  const heading = document.createElement('h2');
  heading.textContent = title;
  const copy = document.createElement('button');
  copy.type = 'button';
  copy.textContent = '复制内容';
  const close = document.createElement('button');
  close.type = 'button';
  close.textContent = '关闭';
  close.setAttribute('aria-label', '关闭' + title);
  close.onclick = () => dialog.close();
  const body = document.createElement('div');
  body.className = 'ui-dialog-body';
  body.append(typeof content === 'string' ? document.createTextNode(content) : content);
  const copyStatus = document.createElement('p');
  copyStatus.setAttribute('aria-live', 'polite');
  copyStatus.hidden = true;
  copy.onclick = async () => {
    try {
      await navigator.clipboard.writeText(body.innerText);
      copyStatus.textContent = '已复制';
    } catch (error) { copyStatus.textContent = '复制失败：' + error.message; }
    copyStatus.hidden = false;
  };
  header.append(heading, copy, close);
  dialog.append(header, body, copyStatus);
  button.onclick = () => {
    dialog.showModal();
    button.setAttribute('aria-expanded', 'true');
  };
  dialog.addEventListener('close', () => {
    button.setAttribute('aria-expanded', 'false');
    button.focus();
  });
  entry.append(button, dialog);
  return entry;
}

export function setFeedback(host, title, message, retry) {
  if (host.dataset.feedback === message && host.dataset.feedbackTitle === title && host.querySelector('.ui-help-trigger')) {
    const retryButton = host.querySelector('[data-ui-retry]');
    if (retryButton && retry) { retryButton.onclick = retry; return; }
    if (!retryButton && !retry) return;
  }
  host.replaceChildren();
  host.dataset.feedback = message || '';
  host.dataset.feedbackTitle = title;
  host.classList.add('ui-status');
  host.removeAttribute('data-tone');
  host.setAttribute('aria-live', 'polite');
  if (!message) return;
  host.dataset.tone = 'danger';
  host.append(document.createTextNode(title), detailEntry(title, message, { label: '详情' }));
  if (retry) {
    const button = document.createElement('button');
    button.type = 'button';
    button.className = 'ui-help-trigger';
    button.dataset.uiRetry = '';
    button.textContent = '重试';
    button.onclick = retry;
    host.append(button);
  }
}
