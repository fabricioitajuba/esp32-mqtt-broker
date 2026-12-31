# 📡 ESP32 MQTT Broker

![Badge Licença](https://shields.io/badge/Licenca-MIT-blue)
![Badge Plataforma](https://shields.io/badge/Plataforma-ESP32-green)
![Badge Versão](https://shields.io/badge/Versao-v1.0.0-orange)

Broker MQTT completo embarcado diretamente no **ESP32**, desenvolvido em C utilizando o framework **ESP-IDF**. Permite comunicação local ultrarrápida entre dispositivos IoT na mesma rede Wi-Fi, além de contar com uma ponte (Bridge) opcional e bidirecional para brokers na nuvem (HiveMQ Cloud / EMQX Cloud) e interface web integrada para gerenciamento e atualização OTA.

---

## 🚀 Gravação Direta pelo Navegador (Web Serial)

Você não precisa instalar nenhuma ferramenta ou compilador para testar o projeto. Conecte seu ESP32 na porta USB e grave o firmware diretamente pelo navegador (**Google Chrome** ou **Microsoft Edge**):

[![Gravar Firmware no ESP32](https://shields.io/badge/GRAVAR_FIRMWARE-ESP32-2ea44f?style=for-the-badge)](https://fabricioitajuba.github.io/esp32-mqtt-broker/)

---

## 📦 Download Manual dos Binários (Histórico de Versões)

Caso prefira gravar utilizando o `esptool.py` ou realizar atualização via interface web (OTA), todos os binários compilados e versões anteriores ficam disponíveis na aba de Releases:

* 👉 **[Acessar Todas as Versões (Releases)](https://github.com/fabricioitajuba/esp32-mqtt-broker/releases)**

---

## ✨ Principais Funcionalidades

* **Broker MQTT Local:** Servidor MQTT rodando nativamente no ESP32 sem depender de internet ou servidores externos (Raspberry Pi/PC).
* **Ponte para Nuvem (MQTT Bridge):** Integração opcional via TLS (`mqtts://`) para sincronizar tópicos locais com brokers na nuvem (como HiveMQ Cloud e EMQX Cloud), com proteção nativa contra loops de mensagens.
* **Interface Web Embarcada:** Dashboard completo acessível pelo navegador com sistema de login, monitoramento de status em tempo real, configuração de Wi-Fi (STA/AP), ajuste de IP estático/DNS e configuração da ponte na nuvem.
* **Atualização OTA (Over-The-Air):** Atualize o firmware do ESP32 diretamente pela interface web enviando o arquivo `.bin`, sem precisar desconectar o dispositivo do local instalado.
* **Armazenamento Não-Volátil (NVS):** Todas as credenciais e configurações ficam salvas na memória flash do ESP32.

---

## 🛠️ Como Usar (Primeira Configuração)

1. **Gravação:** Utilize o **[Gravador Web Serial](https://fabricioitajuba.github.io/esp32-mqtt-broker/)** para gravar o firmware no ESP32.
2. **Conexão Inicial (Modo AP):** Na primeira inicialização, o ESP32 criará uma rede Wi-Fi própria (Access Point). Conecte-se a ela pelo celular ou computador.
3. **Acesso ao Painel:** Abra o navegador e acesse **`http://192.168.7.1`** (ou verifique o endereço IP exibido no monitor serial USB).
4. **Configuração:** Faça login no painel, configure os dados da sua rede Wi-Fi local (e, se desejar, os dados do seu broker na nuvem) e reinicie o dispositivo.
OBS. Caso precise entrar no modo de configuração, ligar, aguardar ~2s (antes do led azul ligar), desligar antes de 5 s e repetir até o 6º ciclo para abrir 192.168.7.1. Muito útil caso não saiba o IP que foi configurado.
---

## 📸 Telas do Sistema

<p align="center">
  <img src="Img/ES32%20mqtt%20broker%2001.png" width="48%" alt="Tela 01" />
  <img src="Img/ES32%20mqtt%20broker%2002.png" width="48%" alt="Tela 02" />
</p>
<p align="center">
  <img src="Img/ES32%20mqtt%20broker%2003.png" width="48%" alt="Tela 03" />
  <img src="Img/ES32%20mqtt%20broker%2004.png" width="48%" alt="Tela 04" />
</p>
<p align="center">
  <img src="Img/ES32%20mqtt%20broker%2005.png" width="48%" alt="Tela 05" />
  <img src="Img/ES32%20mqtt%20broker%2006.png" width="48%" alt="Tela 06" />
</p>
<p align="center">
  <img src="Img/ES32%20mqtt%20broker%2007.png" width="48%" alt="Tela 07" />
  <img src="Img/ES32%20mqtt%20broker%2008.png" width="48%" alt="Tela 08" />
</p>
<p align="center">
  <img src="Img/ES32%20mqtt%20broker%2009.png" width="48%" alt="Tela 09" />
</p>
---

## 💻 Compilação a partir do Código-Fonte

Para compilar o projeto manualmente usando o **ESP-IDF (v5.x / v6.x)**:

```bash
# Clone o repositório:
$ git clone https://github.com/fabricioitajuba/esp32-mqtt-broker
$ cd esp32-mqtt-broker

# Para compilar:
$ make build_merged

# Para gravar:
$ make flash_merged

# Para limpar a compilação:
$ make fullclean
```

---

## 📄 Licença

Este projeto está licenciado sob a **Licença MIT** — consulte o arquivo [LICENSE](LICENSE) para obter mais detalhes.
