import json, io, os
here = os.path.dirname(os.path.abspath(__file__))
p = os.path.join(here, 'app_config.json')
persona = io.open(os.path.join(here, 'persona.txt'), encoding='utf-8').read().strip()
d = json.load(open(p, 'r', encoding='utf-8'))
d['persona'] = persona
# 密钥从环境变量读取；未设置时写入占位符，避免把真实密钥提交到仓库。
d['deepseek_api_key'] = os.environ.get('DEEPSEEK_API_KEY', 'sk-your-deepseek-api-key')
d['qq_app_secret'] = os.environ.get('QQ_APP_SECRET', 'your-qq-app-secret')
json.dump(d, open(p, 'w', encoding='utf-8'), ensure_ascii=False, indent=2)
print('persona written, len =', len(d['persona']))
print('llm_mode =', d['llm_mode'], ', model =', d['deepseek_model'])
