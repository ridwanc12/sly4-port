# goals.py [JOB REGEX]: the goals of each job in file order, with the name hash that --warp ":h_..." uses
import glob,os,re,sys,xml.etree.ElementTree as ET
def nh(s):
    r=0
    for c in s.upper(): r=(r*31+ord(c))&0xffffffff
    return r
J=os.environ.get('SLY4_JOBXML','work/jobxml')+'/'
for f in sorted(glob.glob(J+'*Goals.xmb.xml')):
    job=re.sub(r'.*Levels_(\w+?)_Jobs_(\w+?)_?Goals.*',r'\1 \2',f)
    if len(sys.argv)>1 and not re.search(sys.argv[1],job): continue
    t=re.sub(r'<!--.*?-->','',open(f,encoding='utf8',errors='replace').read(),flags=re.S)
    try: root=ET.fromstring('<R>'+t+'</R>')
    except ET.ParseError: print('PARSE',f); continue
    goals=[]
    def walk(n):  # a goal inside another goal has no number of its own
        for g in n:
            if g.get('AssociatedLevel') is not None or (g.get('Name') and g.tag.split('}')[-1] in('Goal','GoalSet')): goals.append(g)
            else: walk(g)
    walk(root)
    print('==',job,len(goals))
    if len(sys.argv)>1:
        for i,g in enumerate(goals): print('  %2d h_%08x %s | %s'%(i,nh(g.get('Name') or ''),g.get('Name'),g.get('AssociatedLevel')))
