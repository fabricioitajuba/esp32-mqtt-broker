import { ESPLoader, Transport } from './esptool-bundle.js';

// Variáveis globais de estado do Monitor Serial
let monitorPort = null;
let monitorReader = null;
let monitorWriter = null;
let monitorKeepReading = false;
let readableStreamClosed = null;
let writableStreamClosed = null;

async function carregarRepositorio() {
    let arquivoAtual = '';

    if (window.location.hostname === 'localhost' || window.location.hostname === '127.0.0.1') {
        const container = document.querySelector('.container');
        const aviso = document.createElement('div');
        aviso.style.cssText = 'background:#332701; border-left:4px solid #ffc107; color:#ffda6a; padding:12px; border-radius:6px; margin-bottom:20px; font-size:13px;';
        aviso.innerHTML = '<strong>Atenção:</strong> Você acessou via <code>localhost</code>. Para OTA via Wi-Fi use o <strong>IP da rede local</strong>. Para gravação e monitor via <strong>USB</strong>, mantenha o acesso via <code>localhost</code>.';
        container.insertBefore(aviso, container.children[1]);
    }

    try {
        const resJson = await fetch('version.json?t=' + Date.now());
        if (resJson.ok) {
            const data = await resJson.json();
            arquivoAtual = data.file ? data.file.split('/').pop() : '';
            document.getElementById('latestInfo').innerHTML = `
                <strong>Versão:</strong> v${data.version} <br>
                <strong>Arquivo:</strong> ${arquivoAtual} <br>
                <strong>Notas:</strong> <em>${data.notes}</em>
            `;
        }
    } catch (e) {
        document.getElementById('latestInfo').innerText = 'version.json ainda não gerado (rode make build).';
    }

    try {
        const resFiles = await fetch('files.json?t=' + Date.now());
        if (!resFiles.ok) throw new Error('files.json não encontrado');

        const links = (await resFiles.json()).sort().reverse();
        const tbody = document.getElementById('listaFirmwares');
        tbody.innerHTML = '';

        if (links.length === 0) {
            tbody.innerHTML = '<tr><td colspan="2">Nenhum arquivo .bin encontrado.</td></tr>';
            return;
        }

        const baseUrl = window.location.href.substring(0, window.location.href.lastIndexOf('/'));

        links.forEach(file => {
            const isLatest = (file === arquivoAtual);
            const badge = isLatest ? '<span class="badge">Atual</span>' : '';
            const fullUrl = `${baseUrl}/versions/${file}`;

            tbody.innerHTML += `
                <tr>
                    <td><strong>${file}</strong>${badge}</td>
                    <td>
                        <button onclick="copiarUrl('${fullUrl}', this)" class="btn-copy">Copiar URL</button>
                        <a href="versions/${file}" download class="btn-download">Baixar</a>
                        <button onclick="gravarViaUsb('${file}', this)" class="btn-flash">Gravar USB</button>
                    </td>
                </tr>
            `;
        });
    } catch (e) {
        document.getElementById('listaFirmwares').innerHTML =
            '<tr><td colspan="2">Nenhum arquivo .bin encontrado (rode make build).</td></tr>';
    }
}

let serialLineBuffer = '';

function logUsb(msg, addNewLine = true) {
    const logEl = document.getElementById('usbLog');
    serialLineBuffer += addNewLine ? (msg + '\n') : msg;

    const linhas = serialLineBuffer.split('\n');
    serialLineBuffer = linhas.pop();

    for (const linha of linhas) {
        const escapado = linha
            .replace(/&/g, '&amp;')
            .replace(/</g, '&lt;')
            .replace(/>/g, '&gt;');

        const formatado = escapado.replace(
            /(http:\/\/\d{1,3}(?:\.\d{1,3}){3}(?::\d+)?)/g,
            '<a href="$1" target="_blank" style="color: #38bdf8; font-weight: bold; text-decoration: underline; cursor: pointer;">$1</a>'
        );

        logEl.insertAdjacentHTML('beforeend', formatado + '\n');
    }

    logEl.scrollTop = logEl.scrollHeight;
}

function limparTerminal() {
    serialLineBuffer = '';
    document.getElementById('usbLog').textContent = '';
}

async function fecharTerminal() {
    if (monitorPort) {
        await pararMonitorSerial();
    }
    document.getElementById('usbTerminalBox').style.display = 'none';
}

async function alternarMonitorSerial() {
    if (monitorPort) {
        await pararMonitorSerial();
    } else {
        await iniciarMonitorSerial();
    }
}

async function iniciarMonitorSerial() {

    if (!('serial' in navigator)) {
        alert('Use Google Chrome ou Edge acessando via "http://localhost" para usar a porta serial.');
        return;
    }

    const btn = document.getElementById('btnToggleMonitor');
    const terminalBox = document.getElementById('usbTerminalBox');
    const titleEl = document.getElementById('terminalTitle');
    const inputRow = document.getElementById('serialInputRow');

    try {
        monitorPort = await navigator.serial.requestPort();
        await monitorPort.open({ baudRate: 115200 });

        // Libera DTR e RTS para o ESP32 não ficar preso em Reset/Bootloader
        await monitorPort.setSignals({ dataTerminalReady: false, requestToSend: false });

        terminalBox.style.display = 'block';
        inputRow.style.display = 'flex';
        titleEl.innerText = 'Monitor Serial Ativo (115200 bps)';
        btn.innerText = 'Desconectar Monitor Serial';
        btn.classList.add('active');

        limparTerminal();
        logUsb('--- Monitor Serial Conectado (115200 bps) ---');

        const textEncoder = new TextEncoderStream();
        writableStreamClosed = textEncoder.readable.pipeTo(monitorPort.writable);
        monitorWriter = textEncoder.writable.getWriter();

        const textDecoder = new TextDecoderStream();
        readableStreamClosed = monitorPort.readable.pipeTo(textDecoder.writable);
        monitorReader = textDecoder.readable.getReader();

        monitorKeepReading = true;
        lerLoopSerial();

        // Faz um reset limpo no ESP32 para exibir o boot completo desde o início
        await reiniciarEsp32Monitor();

    } catch (err) {
        if (monitorPort) {
            try { await monitorPort.close(); } catch (e) {}
            monitorPort = null;
        }
        if (err.name !== 'NotFoundError') {
            terminalBox.style.display = 'block';
            logUsb(`[ERRO MONITOR] ${err.message}`);
        }
    }
}

async function reiniciarEsp32Monitor() {
    if (!monitorPort) return;
    try {
        // Sequência padrão de reset para ESP32 (CP2102 / CH340 / USB Nativo)
        await monitorPort.setSignals({ dataTerminalReady: false, requestToSend: true });
        await new Promise(r => setTimeout(r, 100));
        await monitorPort.setSignals({ dataTerminalReady: false, requestToSend: false });
        await new Promise(r => setTimeout(r, 50));
    } catch (e) {
        logUsb(`[Aviso Reset] ${e.message}`);
    }
}

async function lerLoopSerial() {
    try {
        while (monitorKeepReading && monitorReader) {
            const { value, done } = await monitorReader.read();
            if (done) break;
            if (value) {
                logUsb(value, false);
            }
        }
    } catch (err) {
        if (monitorKeepReading) {
            logUsb(`\n[Conexão interrompida: ${err.message}]`);
        }
    }
}

async function enviarComandoSerial() {
    const input = document.getElementById('serialInput');
    const texto = input.value;
    if (!monitorWriter || !texto) return;

    try {
        await monitorWriter.write(texto + '\r\n');
        input.value = '';
    } catch (err) {
        logUsb(`\n[Erro ao enviar: ${err.message}]`);
    }
}

async function pararMonitorSerial() {
    monitorKeepReading = false;
    const btn = document.getElementById('btnToggleMonitor');
    const titleEl = document.getElementById('terminalTitle');
    const inputRow = document.getElementById('serialInputRow');

    try {
        if (monitorReader) {
            await monitorReader.cancel();
            await readableStreamClosed.catch(() => {});
            monitorReader = null;
        }
        if (monitorWriter) {
            await monitorWriter.close();
            await writableStreamClosed.catch(() => {});
            monitorWriter = null;
        }
        if (monitorPort) {
            await monitorPort.setSignals({ dataTerminalReady: false, requestToSend: false });
            await monitorPort.close();
            monitorPort = null;
        }
    } catch (e) {
        monitorPort = null;
    }

    btn.innerText = 'Abrir Monitor Serial (115200)';
    btn.classList.remove('active');
    titleEl.innerText = 'Terminal USB';
    inputRow.style.display = 'none';
    logUsb('\n--- Monitor Serial Desconectado ---');
}

// ==========================================
// GRAVAÇÃO VIA USB (WEB SERIAL + ESPTOOL-JS)
// ==========================================

async function baixarBinario(url) {
    const response = await fetch(url + '?t=' + Date.now());
    if (!response.ok) {
        throw new Error(`Arquivo não encontrado no servidor: ${url}`);
    }
    const buffer = await response.arrayBuffer();
    const bytes = new Uint8Array(buffer);
    let binary = '';
    for (let i = 0; i < bytes.byteLength; i++) {
        binary += String.fromCharCode(bytes[i]);
    }
    return binary;
}

async function gravarViaUsb(fileName, btn) {
    if (!('serial' in navigator)) {
        alert('Use Chrome ou Edge acessando via "http://localhost" para habilitar a gravação USB.');
        return;
    }

    // Se o monitor serial estiver aberto, fecha antes de gravar para liberar a porta
    if (monitorPort) {
        await pararMonitorSerial();
    }

    const fullFlash = document.getElementById('chkFullFlash').checked;
    const terminalBox = document.getElementById('usbTerminalBox');
    const titleEl = document.getElementById('terminalTitle');
    const inputRow = document.getElementById('serialInputRow');

    terminalBox.style.display = 'block';
    inputRow.style.display = 'none';
    titleEl.innerText = 'Terminal de Gravação USB';
    limparTerminal();

    const espTerminal = {
        clean() { limparTerminal(); },
        writeLine(data) { logUsb(data); },
        write(data) { logUsb(data, false); }
    };

    const allFlashBtns = document.querySelectorAll('.btn-flash');
    allFlashBtns.forEach(b => b.disabled = true);
    const origText = btn.innerText;
    btn.innerText = 'Gravando...';

    let transport;
    try {
        logUsb(`Iniciando preparação para: ${fileName}`);
        logUsb(`Modo: ${fullFlash ? 'Gravação Completa (Bootloader + Partições + App)' : 'Apenas Aplicação (ota_0)'}`);
        logUsb('Selecione a porta USB/COM do ESP32 na janela do navegador...');

        const device = await navigator.serial.requestPort();
        transport = new Transport(device, true);

        logUsb('Conectando ao ESP32 (segure o botão BOOT se demorar)...');
        const loader = new ESPLoader({
            transport,
            baudrate: 115200,
            terminal: espTerminal
        });

        await loader.main();

        const fileArray = [];

        if (fullFlash) {
            logUsb('Baixando arquivos base (bootloader e tabela de partições)...');
            const bootloaderData = await baixarBinario('base/bootloader.bin');
            const partTableData = await baixarBinario('base/partition-table.bin');

            fileArray.push({ data: bootloaderData, address: 0x1000 });
            fileArray.push({ data: partTableData, address: 0x8000 });

            try {
                const otaData = await baixarBinario('base/ota_data_initial.bin');
                fileArray.push({ data: otaData, address: 0xf000 });
            } catch (e) {
                logUsb('Aviso: ota_data_initial.bin não encontrado (seguindo sem ele).');
            }
        }

        logUsb(`Baixando firmware ${fileName}...`);
        const appData = await baixarBinario(`versions/${fileName}`);
        fileArray.push({ data: appData, address: 0x20000 });

        logUsb('Gravando arquivos na memória Flash...');
        await loader.writeFlash({
            fileArray: fileArray,
            flashSize: 'keep',
            eraseAll: false,
            compress: true,
            reportProgress: (fileIndex, written, total) => {
                const pct = Math.round((written / total) * 100);
                if (pct % 20 === 0 || pct === 100) {
                    logUsb(`Arquivo [${fileIndex + 1}/${fileArray.length}] - Progresso: ${pct}%`);
                }
            }
        });

        logUsb('Gravação concluída com sucesso! Reiniciando ESP32...');
        await loader.hardReset();
        logUsb('Dica: Clique em "Abrir Monitor Serial (115200)" acima para acompanhar o boot.');

    } catch (err) {
        logUsb(`\n[ERRO] ${err.message}`);
    } finally {
        if (transport) {
            await transport.disconnect();
        }
        allFlashBtns.forEach(b => b.disabled = false);
        btn.innerText = origText;
    }
}

// ==========================================
// CÓPIA DE URL PARA OTA
// ==========================================

function copiarUrl(url, btn) {
    const confirmarCopia = () => {
        const orig = btn.innerText;
        btn.innerText = 'Copiado!';
        btn.style.backgroundColor = '#17a2b8';
        setTimeout(() => {
            btn.innerText = orig;
            btn.style.backgroundColor = '#28a745';
        }, 2000);
    };

    if (navigator.clipboard && window.isSecureContext) {
        navigator.clipboard.writeText(url).then(confirmarCopia).catch(() => copiarFallback(url, confirmarCopia));
    } else {
        copiarFallback(url, confirmarCopia);
    }
}

function copiarFallback(texto, callback) {
    const tempInput = document.createElement('textarea');
    tempInput.value = texto;
    tempInput.style.position = 'fixed';
    tempInput.style.left = '-9999px';
    document.body.appendChild(tempInput);
    tempInput.select();
    tempInput.setSelectionRange(0, 99999);

    try {
        document.execCommand('copy');
        callback();
    } catch (err) {
        prompt('Não foi possível copiar automaticamente. Copie a URL abaixo:', texto);
    }

    document.body.removeChild(tempInput);
}

// Expõe as funções para os atributos onclick do HTML
window.gravarViaUsb = gravarViaUsb;
window.copiarUrl = copiarUrl;
window.fecharTerminal = fecharTerminal;
window.limparTerminal = limparTerminal;
window.alternarMonitorSerial = alternarMonitorSerial;
window.enviarComandoSerial = enviarComandoSerial;
window.reiniciarEsp32Monitor = reiniciarEsp32Monitor;

carregarRepositorio();
