import { useEffect, useRef, useState } from 'react'
import './App.css'

const initialColors = ['#ff5000', '#00b4ff', '#dc00b4']

function normalizeDeviceHost(value) {
  return value.trim().replace(/^(https?|wss?):\/\//, '').split('/')[0]
}

function hexToRgb(hex) {
  const normalized = hex.replace('#', '')
  return {
    r: Number.parseInt(normalized.slice(0, 2), 16),
    g: Number.parseInt(normalized.slice(2, 4), 16),
    b: Number.parseInt(normalized.slice(4, 6), 16),
  }
}

function App() {
  const [deviceIp, setDeviceIp] = useState('192.168.0.109')
  const [connectionState, setConnectionState] = useState('disconnected')
  const [photoUrl, setPhotoUrl] = useState('')
  const [photoSource, setPhotoSource] = useState('Очікування кадру')
  const [captureState, setCaptureState] = useState('idle')
  const [colors, setColors] = useState(initialColors)
  const [ledState, setLedState] = useState('Готовий до тесту')
  const [activity, setActivity] = useState('Система готова')
  const socketRef = useRef(null)
  const photoUrlRef = useRef('')

  const host = normalizeDeviceHost(deviceIp)
  const httpBase = host ? `http://${host}` : ''

  useEffect(() => () => {
    socketRef.current?.close()
    if (photoUrlRef.current) URL.revokeObjectURL(photoUrlRef.current)
  }, [])

  function showPhoto(blob, source) {
    const nextUrl = URL.createObjectURL(blob)
    if (photoUrlRef.current) URL.revokeObjectURL(photoUrlRef.current)
    photoUrlRef.current = nextUrl
    setPhotoUrl(nextUrl)
    setPhotoSource(source)
  }

  function connect() {
    if (connectionState === 'connected' || connectionState === 'connecting') {
      socketRef.current?.close()
      socketRef.current = null
      setConnectionState('disconnected')
      setActivity('З’єднання закрито')
      return
    }

    if (!host) {
      setConnectionState('error')
      setActivity('Вкажіть IP-адресу або hostname')
      return
    }

    setConnectionState('connecting')
    setActivity(`Підключення до ${host}`)
    const socket = new WebSocket(`ws://${host}/ws`)
    socket.binaryType = 'blob'
    socket.onopen = () => {
      socketRef.current = socket
      setConnectionState('connected')
      setActivity('WebSocket підключено')
    }
    socket.onmessage = (event) => {
      const blob = event.data instanceof Blob
        ? event.data
        : new Blob([event.data], { type: 'image/jpeg' })
      showPhoto(blob, 'Кадр із кнопки ESP32')
      setActivity(`Отримано JPEG · ${(blob.size / 1024).toFixed(1)} KB`)
    }
    socket.onerror = () => {
      setConnectionState('error')
      setActivity('Не вдалося підключитися до WebSocket')
    }
    socket.onclose = () => {
      if (socketRef.current === socket) socketRef.current = null
      setConnectionState('disconnected')
      setActivity('WebSocket відключено')
    }
    socketRef.current = socket
  }

  async function capturePhoto() {
    if (!httpBase) return
    setCaptureState('loading')
    setActivity('Завантаження кадру з камери')
    try {
      const response = await fetch(`${httpBase}/capture?ts=${Date.now()}`)
      if (!response.ok) throw new Error(`HTTP ${response.status}`)
      const blob = await response.blob()
      showPhoto(blob, 'Ручний capture')
      setCaptureState('success')
      setActivity(`Кадр отримано · ${(blob.size / 1024).toFixed(1)} KB`)
    } catch (error) {
      setCaptureState('error')
      setActivity(`Capture не вдався: ${error.message}`)
    }
  }

  async function testLed() {
    if (!httpBase) return
    setLedState('Надсилання команди...')
    try {
      const response = await fetch(`${httpBase}/led`, {
        method: 'POST',
        headers: { 'Content-Type': 'application/json' },
        body: JSON.stringify(colors.map(hexToRgb)),
      })
      const result = await response.json()
      if (!response.ok) throw new Error(result.error || `HTTP ${response.status}`)
      setLedState(`${result.colors} кольори · ${result.interval_ms / 1000} с`)
      setActivity('LED-анімацію запущено')
    } catch (error) {
      setLedState('Помилка команди')
      setActivity(`LED не відповів: ${error.message}`)
    }
  }

  function resetLed() {
    setColors(initialColors)
    setLedState('Готовий до тесту')
    setActivity('Палітру скинуто')
  }

  function updateColor(index, value) {
    setColors((currentColors) => currentColors.map((color, colorIndex) => (
      colorIndex === index ? value : color
    )))
  }

  function addColor() {
    if (colors.length < 8) setColors((currentColors) => [...currentColors, '#ffffff'])
  }

  function removeColor(index) {
    if (colors.length > 1) {
      setColors((currentColors) => currentColors.filter((_, colorIndex) => colorIndex !== index))
    }
  }

  const connectionLabel = {
    connected: 'Підключено',
    connecting: 'Підключення',
    error: 'Помилка',
    disconnected: 'Не підключено',
  }[connectionState]

  return (
    <div className="app-shell">
      <header className="topbar">
        <div className="brand-lockup">
          <span className="brand-mark">S3</span>
          <div>
            <p className="eyebrow">CAMERA CONTROL / LOCAL NETWORK</p>
            <p className="brand-name">Edge capture console</p>
          </div>
        </div>
        <div className={`connection-pill ${connectionState}`}>
          <span className="status-dot" />
          {connectionLabel}
        </div>
      </header>

      <main>
        <section className="intro-band reveal">
          <div>
            <p className="eyebrow accent-label">ESP32-S3 N16R8 CAM</p>
            <h1>Кадри з краю мережі.</h1>
            <p className="intro-copy">Живий канал від плати до браузера. Кнопка на корпусі надсилає JPEG сюди через WebSocket.</p>
          </div>
          <form className="connection-form" onSubmit={(event) => { event.preventDefault(); connect() }}>
            <label htmlFor="device-ip">Адреса пристрою</label>
            <div className="input-row">
              <input id="device-ip" value={deviceIp} onChange={(event) => setDeviceIp(event.target.value)} placeholder="192.168.0.109" spellCheck="false" />
              <button className="primary-button" type="submit">{connectionState === 'connected' ? 'Від’єднати' : 'З’єднатись'}</button>
            </div>
            <span className="endpoint-note">ws://{host || 'device.local'}/ws</span>
          </form>
        </section>

        <div className="dashboard-grid">
          <section className="panel preview-panel reveal reveal-delay-one">
            <div className="panel-heading">
              <div>
                <p className="eyebrow">01 / VIEWFINDER</p>
                <h2>Останній кадр</h2>
              </div>
              <span className="source-tag">{photoSource}</span>
            </div>
            <div className={`photo-stage ${photoUrl ? 'has-photo' : ''}`}>
              {photoUrl ? <img src={photoUrl} alt="Останній кадр із ESP32-CAM" /> : <div className="empty-viewfinder"><span className="crosshair" /><strong>Сигнал відсутній</strong><span>Підключіть плату або натисніть ручний capture</span></div>}
            </div>
            <div className="capture-bar">
              <div className="capture-status"><span className={`capture-indicator ${captureState}`} />{activity}</div>
              <button className="outline-button" type="button" onClick={capturePhoto} disabled={captureState === 'loading'}>{captureState === 'loading' ? 'Завантаження...' : 'Зробити фото'}</button>
            </div>
          </section>

          <section className="panel led-panel reveal reveal-delay-two">
            <div className="panel-heading">
              <div>
                <p className="eyebrow">02 / LIGHT ARRAY</p>
                <h2>Тест LED</h2>
              </div>
              <span className="gpio-label">GPIO48</span>
            </div>
            <p className="panel-copy">Зберіть послідовність кольорів. Плата перемикатиме їх кожні 2 секунди.</p>
            <div className="color-list">
              {colors.map((color, index) => (
                <div className="color-row" key={`${index}-${color}`}>
                  <span className="color-index">0{index + 1}</span>
                  <input aria-label={`Колір ${index + 1}`} className="color-picker" type="color" value={color} onChange={(event) => updateColor(index, event.target.value)} />
                  <span className="hex-value">{color.toUpperCase()}</span>
                  <button className="remove-button" type="button" onClick={() => removeColor(index)} disabled={colors.length === 1} aria-label={`Видалити колір ${index + 1}`}>×</button>
                </div>
              ))}
            </div>
            <div className="led-actions">
              <button className="text-button" type="button" onClick={addColor} disabled={colors.length === 8}>+ Додати колір</button>
              <button className="text-button muted" type="button" onClick={resetLed}>Скинути</button>
            </div>
            <button className="led-button" type="button" onClick={testLed}><span className="led-preview" />Запустити послідовність</button>
            <div className="led-result"><span className="status-dot" />{ledState}</div>
          </section>
        </div>

        <section className="info-strip reveal reveal-delay-three">
          <div><span className="strip-label">TRANSPORT</span><strong>WebSocket / binary JPEG</strong></div>
          <div><span className="strip-label">CAPTURE</span><strong>XGA · 1024 × 768</strong></div>
          <div><span className="strip-label">HARDWARE</span><strong>Button · GPIO1 → GND</strong></div>
        </section>
      </main>
      <footer><span>LOCAL DEVICE CONSOLE</span><span>ESP32-S3 / OV3660</span></footer>
    </div>
  )
}

export default App
