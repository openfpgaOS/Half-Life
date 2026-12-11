"""Write barriers for the two indexed fields in the pinned stock game.

All explicit member assignments (including non-entvars members) go through
the range-checked store. Generic deserialization suspends indexing separately.
No ABI/layout/type changes and no edits to upstream checkouts are required.
"""
import re

STORE = re.compile(r'\b([A-Za-z_]\w*(?:(?:->|\.)[A-Za-z_]\w*)*(?:->|\.)(?:classname|targetname))\s*=(?!=)\s*([^;]+);')
SOLID = re.compile(r'\b([A-Za-z_]\w*(?:(?:->|\.)[A-Za-z_]\w*)*(?:->|\.)solid)\s*=(?!=)\s*([^;]+);')
MOVETYPE = re.compile(r'\b([A-Za-z_]\w*(?:(?:->|\.)[A-Za-z_]\w*)*(?:->|\.)movetype)\s*=(?!=)\s*([^;]+);')

# These barriers also match non-entvars members; the engine range/offset check
# rejects them. Preserve the lvalue evaluation count and statement grouping.
LV = r'(?:[A-Za-z_]\w*(?:\[[^\]\n]+\])?)(?:(?:->|\.)[A-Za-z_]\w*(?:\[[^\]\n]+\])?)*'
SCHEDULE = re.compile(r'\b('+LV+r'(?:->|\.)(?:nextthink|flags|basevelocity)(?:\.[xyz]|\[[^\]\n]+\])?)\s*([+*/|&^-]?=)(?!=)\s*([^;]+);')
SPATIAL = re.compile(r'\b('+LV+r'(?:->|\.)(?:absmin|absmax)(?:\.[xyz]|\[[^\]\n]+\])?)\s*([+*/-]?=)(?!=)\s*([^;]+);')
# Stores to the two fields the per-frame edict scans cache (pocket_pack_skip.inc).
# entity_state_t outputs of the packing callbacks are not edicts.
PACK = re.compile(r'\b('+LV+r'(?:->|\.)(?:effects|modelindex))\s*([+*/|&^-]?=)(?!=)\s*([^;]+);')
PACKLEFT = re.compile(r'(?:->|\.)(?:effects|modelindex)\s*(?:(?:[+*/|&^%-]|<<|>>)?=(?!=)|\+\+|--)|\b(?:SetBits|ClearBits)\([^;\n]*(?:->|\.)effects\s*,')
PACKBITS = re.compile(r'\b(SetBits|ClearBits)\(\s*('+LV+r'(?:->|\.)effects)\s*,\s*([^;]+)\);')
BITS = re.compile(r'\b(SetBits|ClearBits)\(\s*('+LV+r'(?:->|\.)flags)\s*,\s*([^;]+)\);')

# Stores to v.takedamage: autoaim visits only edicts that may be DAMAGE_AIM
# (pocket aim index in diagnostics.c). physent_t copies are not edicts.
AIM = re.compile(r'\b('+LV+r'(?:->|\.)takedamage)\s*([+*/-]?=)(?!=)\s*([^;]+);')
AIMLEFT = re.compile(r'(?:->|\.)takedamage\s*(?:[+*/-]?=(?!=)|\+\+|--)')

def algorithms(text):
    text=text.replace('VARS( tr.pHit )->flags += FL_GRAPHED;',
        'HLP_FLAGS_WRITE(&(VARS( tr.pHit )->flags), +=, FL_GRAPHED);')
    text=BITS.sub(lambda m:'HLP_FLAGS_WRITE(&('+m[2]+'), '+('|=' if m[1]=='SetBits' else '&=')+', '+(m[3] if m[1]=='SetBits' else '~('+m[3]+')')+');',text)
    text=PACKBITS.sub(lambda m:'HLP_PACK_WRITE(&('+m[2]+'), '+('|=' if m[1]=='SetBits' else '&=')+', '+(m[3] if m[1]=='SetBits' else '~('+m[3]+')')+');',text)
    text=PACK.sub(lambda m:m[0] if m[1].startswith(('state->','baseline->')) else 'HLP_PACK_WRITE(&('+m[1]+'), '+m[2]+', '+m[3]+');',text)
    # A store the patterns above cannot rewrite would leave the cache stale.
    for m in PACKLEFT.finditer(text):
        if m[0].endswith(',') or not re.search(r'\b(?:state|baseline)$',text[max(0,m.start()-16):m.start()]):
            raise ValueError('Review effects/modelindex store: '+text[text.rfind('\n',0,m.start())+1:text.find('\n',m.end())].strip())
    text=AIM.sub(lambda m:m[0] if m[1].startswith(('pe->','state->')) else 'HLP_AIM_WRITE(&('+m[1]+'), '+m[2]+', '+m[3]+');',text)
    for m in AIMLEFT.finditer(text):
        line=text[text.rfind('\n',0,m.start())+1:text.find('\n',m.end())]
        if 'HLP_AIM_WRITE' not in line and not re.search(r'\b(?:pe|state)$',text[max(0,m.start()-8):m.start()]):
            raise ValueError('Review takedamage store: '+line.strip())
    def write(m):
        kind='FLAGS' if m[1].endswith('flags') else 'THINK' if m[1].endswith('nextthink') else 'SCHEDULE'
        return 'HLP_'+kind+'_WRITE(&('+m[1]+'), '+m[2]+', '+m[3]+');'
    text=SCHEDULE.sub(write,text)
    text=SPATIAL.sub(lambda m:'HLP_SPATIAL_WRITE(&('+m[1]+'), '+m[2]+', '+m[3]+');',text)
    # C vector helpers assign their final argument. Notify only actual output
    # arguments, never reads used to calculate velocity or temporary bounds.
    vector=re.compile(r'\b(Vector(?:Clear|Copy|Add|Subtract|Scale|MA))\(\s*([^;]+?)\s*\);')
    def notify(m):
        dst=m[2].rsplit(',',1)[-1].strip()
        if re.fullmatch(LV+r'(?:->|\.)basevelocity',dst):
            return 'do { '+m[0]+' HLP_ScheduleFieldChanged(&('+dst+')); } while(0);'
        return m[0]
    return vector.sub(notify,text)

def instrument(text):
    text=STORE.sub(lambda m: 'HLP_EntityStringStore(&('+m[1]+'), '+m[2]+');',text)
    text=MOVETYPE.sub(lambda m:'HLP_MOVETYPE_STORE(&('+m[1]+'), '+m[2]+');',text)
    text=SOLID.sub(lambda m: m[0] if m[1] in ('state->solid','baseline->solid','pe->solid')
                     else 'HLP_PHYSICS_STORE(&('+m[1]+'), '+m[2]+');',text)
    return algorithms(text)
