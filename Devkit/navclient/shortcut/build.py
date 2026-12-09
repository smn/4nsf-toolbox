"""Writes the "Send to car" iOS Shortcut as an unsigned file.

    python3 build.py http://172.20.10.2:8080 unsigned.shortcut
    shortcuts sign --mode anyone -i unsigned.shortcut -o "Send to car.shortcut"   # macOS

The shortcut takes what a maps app shares, as text; expands a short link in
it on the phone; and calls /nav?url=EXPANDED&text=TEXT on the unit. The
signed "Send to car.shortcut" beside this script was made this way.
"""
import plistlib,uuid,sys
base,out=sys.argv[1],sys.argv[2]
OBJ="￼"
def U(): return str(uuid.uuid4()).upper()
def tok(parts):
    s="";att={}
    for p in parts:
        if isinstance(p,str): s+=p
        else: att["{%d, 1}"%len(s)]=p; s+=OBJ
    return {"Value":{"string":s,"attachmentsByRange":att},"WFSerializationType":"WFTextTokenString"}
def var(v): return {"Value":v,"WFSerializationType":"WFTextTokenAttachment"}
def o(name,u): return {"Type":"ActionOutput","OutputName":name,"OutputUUID":u}
INP={"Type":"ExtensionInput"}
A=lambda i,p:{"WFWorkflowActionIdentifier":"is.workflow.actions."+i,"WFWorkflowActionParameters":p}
t1,t2,t3=U(),U(),U()
m,e,c,ul=U(),U(),U(),U()
actions=[
 A("detect.text",{"UUID":t1,"WFInput":var(INP)}),
 A("text.combine",{"UUID":t2,"WFTextSeparator":"Custom","WFTextCustomSeparator":" ","text":var(o("Text",t1))}),
 A("urlencode",{"UUID":t3,"WFEncodeMode":"Encode","WFInput":tok([o("Combined Text",t2)])}),
 A("text.match",{"UUID":m,"WFMatchTextPattern":"https?://\\S+","text":tok([o("Combined Text",t2)])}),
 A("url.expand",{"UUID":e,"URL":tok([o("Matches",m)])}),
 A("text.combine",{"UUID":c,"WFTextSeparator":"Custom","WFTextCustomSeparator":" ","text":var(o("Expanded URL",e))}),
 A("urlencode",{"UUID":ul,"WFEncodeMode":"Encode","WFInput":tok([o("Combined Text",c)])}),
]
ut=t3
g=U()
actions=actions+[
 A("downloadurl",{"UUID":g,"WFHTTPMethod":"GET","WFURL":tok([base+"/nav?url=",o("URL Encoded Text",ul),"&text=",o("URL Encoded Text",ut)])}),
 A("notification",{"WFNotificationActionTitle":"Send to car","WFNotificationActionBody":tok([o("Contents of URL",g)])}),
]
wf={"WFWorkflowClientVersion":"2302.0.4","WFWorkflowMinimumClientVersion":900,"WFWorkflowMinimumClientVersionString":"900",
 "WFWorkflowIcon":{"WFWorkflowIconStartColor":463140863,"WFWorkflowIconGlyphNumber":59446},
 "WFWorkflowTypes":["ActionExtension"],"WFWorkflowHasShortcutInputVariables":True,
 "WFWorkflowInputContentItemClasses":["WFURLContentItem","WFStringContentItem","WFLocationContentItem","WFDCMapsLinkContentItem","WFMKMapItemContentItem","WFRichTextContentItem"],
 "WFWorkflowOutputContentItemClasses":[],"WFWorkflowImportQuestions":[],"WFQuickActionSurfaces":[],
 "WFWorkflowActions":actions}
plistlib.dump(wf,open(out,"wb"),fmt=plistlib.FMT_BINARY)
