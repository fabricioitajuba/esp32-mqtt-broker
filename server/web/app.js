async function carregarResumoOta() {
    const statusBox = document.getElementById('statusOta');

    try {
        const response = await fetch('firmware/version.json?t=' + Date.now());
        if (!response.ok) throw new Error('Falha ao buscar manifesto');

        const data = await response.json();
        statusBox.innerHTML = `
            <strong>Versão ativa no OTA:</strong> v${data.version} <br>
            <small>${data.notes || 'Sem notas de versão.'}</small>
        `;
    } catch (error) {
        statusBox.innerText = 'Não foi possível verificar a versão ativa do firmware.';
    }
}

document.addEventListener('DOMContentLoaded', carregarResumoOta);
