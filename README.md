# Atividade 8 - Aquisicao de Dados em Tempo Real

Projeto PlatformIO/Zephyr para a FRDM-KL25Z usando o acelerometro MMA8451Q como fonte de dados.

## Firmware

O arquivo `src/main.c` implementa:

- thread de aquisicao do acelerometro;
- thread de comunicacao pela UART;
- registro de timestamp em microssegundos para cada amostra;
- calculo de taxa efetiva em linhas `STATS`;
- fila entre aquisicao e comunicacao, com contador de amostras descartadas;
- filtro FIR simples por media movel de 8 amostras;
- modo opcional usando `LOG_INF` do Zephyr para comparar com `printk`.

As linhas de dados seguem o formato:

```text
DATA,seq,timestamp_us,x_milli_ms2,y_milli_ms2,z_milli_ms2,filtered
STATS,acquired,sent,dropped,effective_hz_x100
```

`effective_hz_x100` deve ser dividido por 100. Exemplo: `9876` significa `98.76 Hz`.

## Configuracao dos ensaios

Altere estes defines no topo de `src/main.c`:

```c
#define SAMPLE_PERIOD_US 10000U
#define ENABLE_FIR 0
#define USE_ZEPHYR_LOG 0
#define ACCEL_ODR_HZ 100U
```

Ou use os ambientes prontos do `platformio.ini`:

```sh
/home/helenafh/.platformio/penv/bin/pio run -e frdm_kl25z
/home/helenafh/.platformio/penv/bin/pio run -e frdm_kl25z_fir
/home/helenafh/.platformio/penv/bin/pio run -e frdm_kl25z_log
/home/helenafh/.platformio/penv/bin/pio run -e frdm_kl25z_fast
```

Sugestao de sequencia:

1. Comece com `SAMPLE_PERIOD_US 20000U` e `ACCEL_ODR_HZ 50U`.
2. Reduza o periodo: `10000U`, `5000U`, `2000U`, `1000U`.
3. Em cada taxa, rode primeiro com `ENABLE_FIR 0` e depois com `ENABLE_FIR 1`.
4. Repita algumas taxas com `USE_ZEPHYR_LOG 1` para investigar perdas pelo sistema de Logging.
5. Observe `dropped` nas linhas `STATS` e buracos no campo `seq` pelo script Python.

## Build e upload

```sh
/home/helenafh/.platformio/penv/bin/pio run
/home/helenafh/.platformio/penv/bin/pio run -t upload
```

Para gravar um ambiente especifico:

```sh
/home/helenafh/.platformio/penv/bin/pio run -e frdm_kl25z_fir -t upload
```

## Visualizacao em tempo real

Instale as dependencias em um ambiente virtual local. Como este sistema usa `uv` e bloqueia instalacoes no Python global, use:

```sh
uv venv
uv pip install -r requirements.txt
```

Se preferir usar `venv` diretamente:

```sh
python3 -m venv .venv
.venv/bin/python -m pip install -r requirements.txt
```

Execute:

```sh
.venv/bin/python scripts/plot_realtime.py /dev/ttyACM0 --baud 115200 --axis x --save ensaio.csv
```

O eixo Y mostra aceleracao em `m/s^2`. Para mostrar os tres eixos no mesmo grafico:

```sh
.venv/bin/python scripts/plot_realtime.py /dev/ttyACM0 --baud 115200 --axis all --save ensaio.csv
```

Para visualizar direto no terminal, sem janela grafica:

```sh
.venv/bin/python scripts/plot_realtime.py /dev/ttyACM0 --baud 115200 --axis x --save ensaio.csv --terminal
```

Para diagnosticar exatamente o que chega pela serial:

```sh
.venv/bin/python scripts/plot_realtime.py /dev/ttyACM0 --baud 115200 --axis x --debug
```

Troque `/dev/ttyACM0` pela porta da placa. No Windows, use algo como `COM5`.

## Analise esperada

Use os valores medidos nas linhas `STATS` e no CSV salvo para responder:

1. Maior taxa de aquisicao obtida sem crescimento de perdas.
2. Taxa de aquisicao com `ENABLE_FIR 1`.
3. Diferenca percentual entre as taxas sem/com FIR.
4. Comparacao entre `printk` e `LOG_INF`.
5. Primeira configuracao em que `dropped` aumentou ou apareceram buracos em `seq`.
6. Gargalo: comunicacao se a aquisicao segue alta mas `sent`/UART perdem ritmo; processamento se a taxa efetiva de aquisicao cai ao ativar FIR.
7. Melhor compromisso: maior taxa sem perdas relevantes e com sinal suficientemente suavizado.
