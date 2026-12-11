import React, { useEffect, useRef, useState } from 'react'
import { createPortal } from 'react-dom'

export default function FloatingPanel({ title, open, onClose, children }) {
  const dialog = useRef(null)
  useEffect(() => {
    if (!open) return
    const trigger = document.activeElement
    const node = dialog.current
    node.showModal()
    return () => { node.close(); if (trigger?.isConnected) trigger.focus() }
  }, [open])
  return open ? createPortal(<dialog ref={dialog} className="ui-dialog" aria-label={title} onClose={onClose}>
    <header className="ui-dialog-header"><h2>{title}</h2><button onClick={onClose} aria-label={'关闭' + title}>关闭</button></header>
    <div className="ui-dialog-body">{children}</div>
  </dialog>, document.body) : null
}

export function ErrorNotice({ title = '操作未完成', message, retry }) {
  const [open, setOpen] = useState(false)
  if (!message) return null
  return <span className="ui-status" data-tone="danger" role="alert">{title}
    <button className="ui-help-trigger" onClick={() => setOpen(true)}>详情</button>
    {retry && <button className="ui-help-trigger" onClick={retry}>重试</button>}
    <FloatingPanel title={title} open={open} onClose={() => setOpen(false)}><div className="ui-error-body">{message}</div></FloatingPanel>
  </span>
}
