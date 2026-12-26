"""Desktop front end to the same ROM converter used for the CLI and tests."""
from pathlib import Path
import tkinter as tk
from tkinter import filedialog as dialogs, messagebox as boxes
from concurrent.futures import ThreadPoolExecutor
if __package__:
    from . import romkit as kit
else:
    import romkit as kit

NIGHT="#090f1f"; PANEL="#101d30"; ROW="#18293c"; DIM="#a6bcd0"; WHITE="#edf3ff"
MINT="#6af1db"; INK="#05202a"; GOLD="#ffc278"
def size(n):
    return f"{n/1048576:.2f} MiB" if n>=1048576 else f"{n/1024:,.1f} KiB"

class Studio:
    def __init__(self,root):
        self.root=root
        root.title("TI-8x  /  ROM Studio")
        root.configure(bg=NIGHT)
        root.resizable(True,False)
        self.paths={}
        self.models={s:tk.StringVar(value=kit.NAMES[m]) for s,m in zip(kit.SLOTS,kit.DEFAULT)}
        self.buttons={}
        self.actions=[]
        self.shared=tk.BooleanVar(value=True)
        self.backup=tk.BooleanVar(value=False)
        self.executor=ThreadPoolExecutor(max_workers=1)
        self.busy=False
        self.out=None
        root.protocol("WM_DELETE_WINDOW",self.close)
        wrap=tk.Frame(root,bg=NIGHT,padx=26,pady=22)
        wrap.pack(fill="both",expand=True)
        banner=tk.Frame(wrap,bg=NIGHT)
        banner.pack(fill="x",pady=(0,18))
        art=tk.Canvas(banner,width=204,height=70,bg=NIGHT,highlightthickness=0)
        art.pack(side="right")
        self.landscape(art)
        self.label(banner,"T I - 8 x     /     E M U L A T O R",MINT,9,True).pack(anchor="w")
        self.label(banner,"ROM Studio",WHITE,23,True).pack(anchor="w")
        main=tk.Frame(wrap,bg=NIGHT)
        main.pack(fill="x")
        main.columnconfigure(0,weight=1)
        left=tk.Frame(main,bg=PANEL,padx=17,pady=15)
        left.grid(row=0,column=0,sticky="nsew")
        right=tk.Frame(main,bg=PANEL,padx=19,pady=15)
        right.grid(row=0,column=1,padx=(14,0),sticky="nsew")
        self.label(left,"Calculator library",WHITE,13,True).pack(anchor="w")
        self.label(left,"Choose a model and a raw ROM dump for each slot.",DIM,10).pack(anchor="w",pady=(2,11))
        table=tk.Frame(left,bg=PANEL)
        table.pack(fill="x")
        table.columnconfigure(2,weight=1)
        for i,s in enumerate(kit.SLOTS):
            label=self.label(table,s,MINT,11,True)
            label.grid(row=i,column=0,padx=(0,10),pady=7)
            menu=tk.OptionMenu(table,self.models[s],*kit.NAMES.values(),command=lambda _:self.refresh())
            menu.configure(bg=ROW,fg=WHITE,activebackground="#29425a",activeforeground=WHITE,
                font=("Segoe UI",10),bd=0,highlightthickness=0,width=16,anchor="w",relief="flat",padx=9,pady=7)
            menu["menu"].configure(bg=ROW,fg=WHITE,activebackground=MINT,activeforeground=INK,
                font=("Segoe UI",10),bd=0)
            menu.grid(row=i,column=1,sticky="ew",padx=(0,6))
            self.actions.append(menu)
            self.buttons[s]=self.button(table,"+  Choose file",lambda slot=s:self.choose(slot))
            self.buttons[s].configure(width=20,anchor="w")
            self.buttons[s].grid(row=i,column=2,sticky="ew",padx=(0,5))
            clear=self.button(table,"×",lambda slot=s:self.clear(slot))
            clear.grid(row=i,column=3)
        self.label(left,"Each slot is independent. Only add ROMs you own.",DIM,9).pack(anchor="w",pady=(14,0))
        self.label(right,"CE archive estimate",WHITE,13,True).pack(anchor="w")
        self.count=self.label(right,"0 ROMs",DIM,10)
        self.count.pack(anchor="w",pady=(2,6))
        self.amount=self.label(right,"0 KiB",MINT,22,True)
        self.amount.pack(anchor="w")
        self.bar=tk.Canvas(right,width=224,height=9,bg=ROW,highlightthickness=0)
        self.bar.pack(anchor="w",pady=(8,7))
        self.estimate=self.label(right,"Add a dump to see savings",DIM,9)
        self.estimate.pack(anchor="w")
        self.details=self.label(right,"",WHITE,10)
        self.details.pack(anchor="w",pady=(12,11))
        for label,var in [("Share identical pages",self.shared),("Desktop backup  ·  .tar.xz",self.backup)]:
            b=tk.Checkbutton(right,variable=var,text=label,font=("Segoe UI",10),fg=WHITE,bg=PANEL,
                activebackground=PANEL,activeforeground=MINT,selectcolor=INK,command=self.refresh,
                highlightthickness=0,padx=0)
            b.pack(anchor="w",pady=2)
            self.actions.append(b)
        self.label(right,"Archive overhead and free sectors\nvary by calculator.",DIM,9).pack(anchor="w",pady=(10,0))
        foot=tk.Frame(wrap,bg=NIGHT)
        foot.pack(fill="x",pady=(18,0))
        self.go=self.button(foot,"Export pack",self.export,True)
        self.go.pack(side="right")
        self.button(foot,"Verify folder",self.check).pack(side="right",padx=9)
        self.status=self.label(foot,"",DIM,10)
        self.status.configure(wraplength=490)
        self.status.pack(side="left",anchor="w")
        self.refresh()
        root.update_idletasks()
        root.minsize(root.winfo_reqwidth(),root.winfo_reqheight())

    def label(self,frame,text,fg,pt,bold=False):
        return tk.Label(frame,text=text,bg=frame["bg"],fg=fg,anchor="w",justify="left",
                        font=("Segoe UI",pt,"bold" if bold else "normal"),bd=0,padx=0,pady=1)

    def button(self,frame,text,cmd,primary=False):
        b=tk.Button(frame,text=text,command=cmd,font=("Segoe UI",10,"bold" if primary else "normal"),
            bg=MINT if primary else ROW,fg=INK if primary else WHITE,activebackground="#a6fff0",
            activeforeground=INK,disabledforeground="#8198aa",relief="flat",bd=0,padx=12,
            pady=7,highlightthickness=0,cursor="hand2")
        self.actions.append(b)
        return b

    @staticmethod
    def landscape(c):
        for x,y in [(10,34),(36,12),(61,21),(92,8),(174,15),(196,26),(25,25)]:
            c.create_rectangle(x,y,x+2,y+2,fill=MINT,outline="")
        for i in range(12):
            w=int((36-(i-5.5)**2)**0.5)*4
            c.create_rectangle(131-w,8+i*4,131+w,11+i*4,fill=GOLD if i<7 else "#ea8270",outline="")
        for x,h,color in [(64,38,"#27536e"),(110,27,"#204259"),(158,31,"#326680"),
                          (89,25,"#183247"),(136,19,"#173047")]:
            for i in range(0,h,3):
                c.create_rectangle(x-i,60-h+i,x+i+4,63-h+i,fill=MINT if i<7 and h>30 else color,outline="")
        for x,y,w in [(10,61,184),(55,65,104),(90,69,40)]:
            c.create_rectangle(x,y,x+w,y+1,fill="#365873",outline="")

    def entries(self):
        keys={v:k for k,v in kit.NAMES.items()}
        return [(s,keys[self.models[s].get()],self.paths[s]) for s in kit.SLOTS if s in self.paths]

    def choose(self,s):
        value=dialogs.askopenfilename(title=f"Choose {self.models[s].get()} dump",
            filetypes=[("Raw ROM","*.rom *.bin"),("All files","*.*")])
        if value:self.paths[s]=Path(value);self.refresh()
    def clear(self,s):
        self.paths.pop(s,None);self.refresh()

    def refresh(self):
        if self.busy:return
        for s,b in self.buttons.items():
            value=self.paths[s].name if s in self.paths else "+  Choose file"
            b.configure(text=value if len(value)<=21 else value[:12]+"…"+value[-7:],fg=MINT if s in self.paths else DIM)
        self.bar.delete("all")
        self.go.configure(state="disabled")
        self.amount.configure(text="—")
        self.count.configure(text=f"{len(self.paths)} of 6 slots")
        self.details.configure(text="No files selected\n\n")
        self.estimate.configure(text="Add a dump to see savings")
        self.status.configure(text="Local conversion only. No files are uploaded.",fg=DIM)
        if not self.paths:return
        try:r=kit.plan(self.entries(),self.shared.get())[1]
        except (OSError,ValueError) as e:
            self.status.configure(text=str(e),fg=GOLD)
            self.details.configure(text="Check your selection\n\n")
            return
        ratio=r["variable_bytes"]/r["raw_bytes"]
        self.amount.configure(text=size(r["variable_bytes"]))
        self.bar.create_rectangle(0,0,min(224,max(2,int(224*ratio))),9,fill=MINT,outline="")
        self.estimate.configure(text=f'{size(r["raw_bytes"])} input   /   {(1-ratio)*100:.1f}% saved' if ratio<1 else "All pages distinct plus metadata")
        self.details.configure(text=f'{r["stored_pages"]} pages  ·  {len(r["files"])} AppVars\n'
            f'{r["separate_pages"]-r["stored_pages"]} pages shared across ROMs\nDirect reads from archive')
        self.status.configure(text="Check model choices. ROM size alone can be ambiguous.",fg=DIM)
        self.go.configure(state="normal")

    def check(self):
        value=dialogs.askdirectory(title="Open a ROM Studio export")
        if value:self.start(lambda:kit.verify(value),"Checking pack…","Pack verified")

    def export(self):
        chosen=dialogs.asksaveasfilename(title="Name a new output folder",initialfile="TI8XEMU-ROMs",
            confirmoverwrite=False)
        if not chosen:return
        entries,shared,backup=self.entries(),self.shared.get(),self.backup.get()
        self.start(lambda:kit.export(entries,Path(chosen),shared,backup),"Building and checking all ROMs…","Export verified")

    def start(self,task,message,success):
        self.busy=True
        self.status.configure(text=message,fg=MINT)
        for b in self.actions:b.configure(state="disabled")
        future=self.executor.submit(task)
        def finish():
            if not future.done():self.root.after(80,finish);return
            self.busy=False
            for b in self.actions:b.configure(state="normal")
            self.refresh()
            try:r=future.result()
            except Exception as error:
                self.status.configure(text="Check failed. See details.",fg=GOLD)
                boxes.showerror("ROM Studio",str(error));return
            self.status.configure(text=f'{success}  ·  {len(r["files"])} archived AppVars',fg=MINT)
            boxes.showinfo(success,"Send all .8xv files together to archive. Keep the manifest and any .tar.xz backup on the computer. Back up existing calculator slots before replacing them.")
        self.root.after(80,finish)

    def close(self):
        if not self.busy:
            self.executor.shutdown(wait=False)
            self.root.destroy()

def run():
    window=tk.Tk()
    Studio(window)
    window.mainloop()

if __name__=="__main__":run()
