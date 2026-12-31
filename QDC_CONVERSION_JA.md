# QDC raw / QDF 変換

## raw -> qdf
`python3 tools/qdc_raw_to_qdf.py INPUT.raw OUTPUT.qdf [--verbose]`

QDC rawの磁束遷移間隔を復号し、同期列とCRC-16でブロックごとに確定します。標準A5h配置を前提としないため、非標準ブロックも復元できます。出力は81,936バイトQDFで、ブロック相対間隔を保存します。

## qdf -> raw
`python3 tools/qdf_to_qdc_raw.py INPUT.qdf OUTPUT.raw [--verbose]`

QDFからブロックを復元し、MFM磁束ストリームとして出力します。往復 qdf->raw->qdf でバイト一致を確認済みです。生成rawのQDC実QD書き込みは実機未確認です。
